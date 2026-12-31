#include "capture/screen_recorder.h"

#include "system/gstreamer_api.h"
#include "system/recording_folder.h"
#include "compositors/compositor_platform.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "protocols/async_file_writer.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <expected>
#include <filesystem>
#include <format>
#include <poll.h>
#include <sys/statvfs.h>
#include <utility>

using namespace std::chrono_literals;
using recording::Id;
using recording::Time;

namespace {

  constexpr Logger kLog("screen-recorder");

  // The end drains the encoder; a pipeline that has not finished by then is torn down, and the file plays up to there.
  constexpr Time kEndTimeout = 5s;
  // The same while the shell quits, which cannot wait long.
  constexpr Time kQuitTimeout = 1s;
  // Bounded wait for background teardowns after quitting starts.
  constexpr Time kQuitTeardownTimeout = 500ms;
  // The portal answers in moments, also when the bus has to start it. This ends one that hangs.
  constexpr Time kStartTimeout = 15s;

  constexpr Time kDiskEvery = 2s;
  // Room to end the file, and for everything else that writes there. At 50 Mbit/s two seconds are 13 MB.
  constexpr std::uint64_t kDiskRoom = 200ULL * 1024 * 1024;

  constexpr LogicalRect kTestScreen{.x = 0, .y = 0, .width = 1280, .height = 720};

  // steady_clock is CLOCK_MONOTONIC here, as GStreamer's system clock.
  Time now() { return std::chrono::steady_clock::now().time_since_epoch(); }

  // Like `path`, with a number when there is one already.
  std::string unused(const std::filesystem::path& path) {
    std::filesystem::path free = path;
    std::error_code ec;
    for (int i = 2; std::filesystem::exists(free, ec); ++i) {
      free = path.parent_path() / std::format("{}_{}{}", path.stem().string(), i, path.extension().string());
    }
    return free.string();
  }

  void removeFile(std::string file) {
    andromeda::runFileOpAsync([file = std::move(file)] {
      std::error_code ec;
      std::filesystem::remove(file, ec);
      return !ec;
    });
  }

  std::string recordingPath() {
    const std::time_t time = std::time(nullptr);
    char name[64];
    std::strftime(name, sizeof(name), "Recording_%Y-%m-%d_%H.%M.%S", std::localtime(&time));
    std::error_code ec;
    std::filesystem::create_directories(recording::folder(), ec);
    return unused(recording::folder() / std::format("{}.mp4", name));
  }

  // Nothing when it cannot be told.
  std::optional<std::uint64_t> freeBytes(const std::filesystem::path& folder) {
    struct statvfs info{};
    if (statvfs(folder.c_str(), &info) != 0) {
      return std::nullopt;
    }
    return static_cast<std::uint64_t>(info.f_bavail) * info.f_frsize;
  }

  std::string names(const recording::Sound& sound) {
    if (sound.microphone && sound.computer) {
      return "the microphone and the computer's sound";
    }
    return sound.microphone ? "the microphone" : "the computer's sound";
  }

  // The part of the screen that an area covers, or no crop for a source that is recorded whole. Fails for an area that
  // is not on the screen.
  std::expected<std::optional<CropGeometry>, std::monostate>
  cropFor(const recording::Source& source, const LogicalRect& screen) {
    const auto* area = std::get_if<capture_session::AreaTarget>(&source);
    if (area == nullptr) {
      return std::nullopt;
    }
    const LogicalRect& r = area->rect;
    const int left = std::max(r.x, screen.x);
    const int top = std::max(r.y, screen.y);
    const int right = std::min(r.x + r.width, screen.x + screen.width);
    const int bottom = std::min(r.y + r.height, screen.y + screen.height);
    if (right - left < 2 || bottom - top < 2) {
      return std::unexpected(std::monostate{});
    }
    return CropGeometry{
        .stream = screen,
        .region = {.x = left - screen.x, .y = top - screen.y, .width = right - left, .height = bottom - top},
    };
  }

  std::vector<GstElement*> testPicture(const RecordingPipeline::Make& make) {
    GstElement* src = make("videotestsrc");
    GstElement* filter = make("capsfilter");
    if (src != nullptr && filter != nullptr) {
      gstreamer().gst_util_set_object_arg(G_OBJECT(src), "pattern", "smpte");
      g_object_set(src, "is-live", TRUE, nullptr);
      GstCaps* raw = gstreamer().gst_caps_new_simple(
          "video/x-raw", "width", G_TYPE_INT, kTestScreen.width, "height", G_TYPE_INT, kTestScreen.height, "framerate",
          gstreamer().gst_fraction_get_type(), 30, 1, nullptr
      );
      g_object_set(filter, "caps", raw, nullptr);
      gstreamer().gst_caps_unref(raw);
    }
    return {src, filter};
  }

} // namespace

ScreenRecorder::ScreenRecorder(SessionBus& bus, NotificationManager& notifications, const CompositorPlatform& platform)
    : m_bus(bus), m_notifications(notifications), m_platform(platform) {}

ScreenRecorder::~ScreenRecorder() {
  m_changed = nullptr;
  m_trim = nullptr;
  if (m_preparing.joinable()) {
    m_preparing.join();
  }
  handle(recording::ShellQuits{now()});
  const Time end = now() + kQuitTimeout;
  while (!m_state.finishing.empty() && now() < end) {
    std::vector<pollfd> fds;
    doAddPollFds(fds);
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - now()).count();
    poll(fds.data(), fds.size(), static_cast<int>(std::clamp<std::int64_t>(left, 1, 20)));
    dispatch(fds, 0);
  }
  for (auto& [id, work] : m_work) {
    if (work.pipeline != nullptr) {
      m_tearingDown.push_back(work.pipeline->drop());
    }
  }
  m_work.clear();
  const Time teardownEnd = std::max(end, now() + kQuitTeardownTimeout);
  for (std::future<void>& done : m_tearingDown) {
    if (done.valid()) {
      (void)done.wait_until(std::chrono::steady_clock::time_point(teardownEnd));
    }
  }
  m_tearingDown.clear();
}

// ---- what the user does
// ----------------------------------------------------------------------------------------------

std::string ScreenRecorder::start(recording::Source source, recording::Options options) {
  if (active()) {
    return "a recording is running";
  }
  handle(recording::Start{.source = std::move(source), .options = std::move(options)});
  if (active()) {
    return {};
  }
  const auto* failed = m_state.last.has_value() ? std::get_if<recording::Failed>(&*m_state.last) : nullptr;
  return failed != nullptr && !failed->reason.empty() ? failed->reason : "the recording did not start";
}

void ScreenRecorder::pause() { handle(recording::Pause{now()}); }
void ScreenRecorder::resume() { handle(recording::Resume{now()}); }
void ScreenRecorder::stop() { handle(recording::Stop{now()}); }
void ScreenRecorder::setSound(recording::Sound sound) { handle(recording::SetSound{sound}); }
void ScreenRecorder::save(std::string recording, recording::Range range, recording::ExportFormat format) {
  handle(recording::Export{.file = std::move(recording), .range = range, .format = format});
}
void ScreenRecorder::screenLocked() { handle(recording::ScreenLocked{now()}); }

std::string ScreenRecorder::toggle(std::optional<LogicalRect> region) {
  if (std::holds_alternative<recording::Starting>(m_state.phase)) {
    return "a recording is starting";
  }
  if (active()) {
    stop();
    return {};
  }
  recording::Options options;
  options.sound.computer = true;
  return region.has_value() ? start(capture_session::AreaTarget{*region}, options)
                            : start(capture_session::ScreenTarget{}, options);
}

std::optional<std::chrono::steady_clock::time_point> ScreenRecorder::recordingSince() const {
  const auto* running = std::get_if<recording::Running>(&m_state.phase);
  if (running == nullptr) {
    return std::nullopt;
  }
  return std::chrono::steady_clock::time_point(running->since - running->recorded);
}

std::optional<recording::Source> ScreenRecorder::source() const {
  const auto id = std::visit(
      [](const auto& phase) -> std::optional<Id> {
        if constexpr (requires { phase.id; }) {
          return phase.id;
        } else {
          return std::nullopt;
        }
      },
      m_state.phase
  );
  const auto work = id.has_value() ? m_work.find(*id) : m_work.end();
  return work != m_work.end() ? std::optional(work->second.source) : std::nullopt;
}

std::optional<recording::Sound> ScreenRecorder::sound() const {
  return std::visit(
      [](const auto& phase) -> std::optional<recording::Sound> {
        if constexpr (requires { phase.options; }) {
          return phase.options.sound;
        } else {
          return std::nullopt;
        }
      },
      m_state.phase
  );
}

// ---- what follows from it
// --------------------------------------------------------------------------------------------

void ScreenRecorder::handle(const recording::Event& event) {
  recording::Transition next = recording::transition(m_state, event);
  const bool changed = next.state != m_state;
  m_state = std::move(next.state);
  for (const recording::Effect& effect : next.effects) {
    std::visit([this](const auto& e) { run(e); }, effect);
  }
  if (changed && m_changed) {
    m_changed();
  }
}

void ScreenRecorder::run(const recording::StartPipeline& effect) {
  const Id id = effect.id;
  if (!effect.options.leftOut.empty()) {
    // The one place that asks for it. The compositor cannot do it yet, and a video that shows such a window is worse
    // than none.
    handle(recording::StartFailed{.id = id, .reason = i18n::tr("recording.leave-out-unavailable")});
    return;
  }
  const std::string file = recordingPath();
  if (const auto room = freeBytes(recording::folder()); room.has_value() && *room < kDiskRoom) {
    handle(recording::StartFailed{.id = id, .reason = i18n::tr("recording.disk-full")});
    return;
  }

  Work& work = m_work[id];
  work.source = effect.source;
  if (auto* wanted = std::get_if<capture_session::ScreenTarget>(&work.source)) {
    wanted->output = outputFor(effect.source);
  }
  work.deadline = now() + kStartTimeout;
  const bool testSource =
      std::getenv("ANDROMEDA_RECORD_TEST_SOURCE") != nullptr || std::getenv("NOCTALIA_RECORD_TEST_SOURCE") != nullptr;
  if (testSource && !cropFor(effect.source, kTestScreen).has_value()) {
    startPipeline(id, effect.source, {}, kTestScreen);
    return;
  }
  auto proceed = [this, id, file, testSource, source = effect.source, options = effect.options]() mutable {
    if (!m_work.contains(id)) {
      return;
    }
    if (testSource) {
      whenPrepared(id, [this, id, file, source] {
        startPipeline(id, source, {.id = id, .file = file, .source = testPicture, .crop = {}}, kTestScreen);
      });
      return;
    }
    Work& active = m_work[id];
    active.deadline = now() + kStartTimeout;
    active.cast = std::make_unique<PortalCast>(m_bus);
    const auto* window = std::get_if<capture_session::WindowTarget>(&source);
    PortalCast::Done done =
        [this, id, file, source,
         gone = window != nullptr
             ? recording::Ending::WindowClosed
             : recording::Ending::ScreenRemoved](const std::expected<PortalCast::Stream, std::string>& stream) {
          if (!stream.has_value()) {
            handle(recording::StartFailed{.id = id, .reason = stream.error()});
            return;
          }
          const auto pictures = [&stream](const RecordingPipeline::Make& make) {
            GstElement* src = make("pipewiresrc");
            if (src != nullptr) {
              const std::string path = std::to_string(stream->node);
              g_object_set(src, "path", path.c_str(), "do-timestamp", TRUE, "keepalive-time", 1000, nullptr);
              // Otherwise a recording of a closed window or an unplugged screen would go on with its last picture.
              gstreamer().gst_util_set_object_arg(G_OBJECT(src), "on-disconnect", "eos");
            }
            return std::vector<GstElement*>{src};
          };
          startPipeline(
              id, source, {.id = id, .file = file, .source = pictures, .crop = {}, .sourceGone = gone}, stream->screen
          );
        };
    whenPrepared(id, [this, id, source, pointer = options.pointer, done = std::move(done)]() mutable {
      PortalCast& cast = *m_work[id].cast;
      if (const auto* target = std::get_if<capture_session::WindowTarget>(&source)) {
        cast.open(*target, pointer, std::move(done));
      } else {
        cast.open(capture_session::ScreenTarget{.output = outputFor(source)}, pointer, std::move(done));
      }
    });
  };
  if (m_beforeStart) {
    m_beforeStart(std::move(proceed));
  } else {
    proceed();
  }
}

std::string ScreenRecorder::outputFor(const recording::Source& source) const {
  const WaylandOutput* chosen = nullptr;
  if (const auto* area = std::get_if<capture_session::AreaTarget>(&source)) {
    const LogicalRect& r = area->rect;
    std::int64_t largest = 0;
    for (const WaylandOutput& output : m_platform.outputs()) {
      const std::int64_t width =
          std::min(r.x + r.width, output.logicalX + output.logicalWidth) - std::max(r.x, output.logicalX);
      const std::int64_t height =
          std::min(r.y + r.height, output.logicalY + output.logicalHeight) - std::max(r.y, output.logicalY);
      if (width > 0 && height > 0 && width * height > largest) {
        largest = width * height;
        chosen = &output;
      }
    }
  } else if (
      const auto* screen = std::get_if<capture_session::ScreenTarget>(&source);
      screen != nullptr && !screen->output.empty()
  ) {
    return screen->output;
  }
  if (chosen == nullptr) {
    chosen = m_platform.findOutputByWl(m_platform.preferredInteractiveOutput());
  }
  return chosen != nullptr ? chosen->connectorName : std::string{};
}

void ScreenRecorder::whenPrepared(Id id, std::function<void()> then) {
  if (RecordingPipeline::prepared()) {
    then();
    return;
  }
  m_whenPrepared.emplace_back([this, id, then = std::move(then)] {
    if (m_work.contains(id)) {
      then();
    }
  });
  if (m_preparing.joinable()) {
    return;
  }
  m_preparing = std::thread([this, alive = std::weak_ptr<const void>(m_alive)] {
    RecordingPipeline::prepare();
    DeferredCall::callLaterIfAlive(alive, [this] {
      m_preparing.join();
      for (const auto& next : std::exchange(m_whenPrepared, {})) {
        next();
      }
    });
  });
}

void ScreenRecorder::startPipeline(
    Id id, const recording::Source& source, RecordingPipeline::Setup setup, LogicalRect screen
) {
  const auto crop = cropFor(source, screen);
  if (!crop.has_value()) {
    kLog.warn("the region is not on the recorded display");
    handle(recording::StartFailed{.id = id, .reason = i18n::tr("recording.outside-screen")});
    return;
  }
  setup.crop = *crop;
  const std::string file = setup.file;
  Work& work = m_work[id];
  work.pipeline = std::make_unique<RecordingPipeline>(std::move(setup));
  // The first picture ends it.
  work.deadline = now() + kEndTimeout;
  if (const std::string error = work.pipeline->start(); !error.empty()) {
    handle(recording::StartFailed{.id = id, .reason = error});
    return;
  }
  kLog.info("recording to {}", file);
}

void ScreenRecorder::run(const recording::PausePipeline& effect) {
  if (RecordingPipeline* running = pipeline(effect.id)) {
    running->pause(effect.at);
  }
}

void ScreenRecorder::run(const recording::ResumePipeline& effect) {
  if (RecordingPipeline* running = pipeline(effect.id)) {
    running->resume(effect.at);
  }
}

// Comes once with the first picture, and with every switch after it.
void ScreenRecorder::run(const recording::ApplySound& effect) {
  Work& work = m_work[effect.id];
  if (work.pipeline == nullptr) {
    return;
  }
  work.deadline.reset();
  work.pipeline->setSound(effect.sound);
  kLog.info("microphone {}, computer's sound {}", effect.sound.microphone, effect.sound.computer);
}

void ScreenRecorder::run(const recording::EndFile& effect) {
  if (RecordingPipeline* running = pipeline(effect.id)) {
    m_work[effect.id].deadline = now() + kEndTimeout;
    running->endFile(now());
  }
}

void ScreenRecorder::dropPipeline(Id id, bool keepFile) {
  auto work = m_work.extract(id);
  if (work.empty() || work.mapped().pipeline == nullptr) {
    return;
  }
  std::function<void()> after;
  if (!keepFile) {
    after = [file = work.mapped().pipeline->file()] {
      std::error_code ec;
      std::filesystem::remove(file, ec);
    };
  }
  m_tearingDown.push_back(work.mapped().pipeline->drop(std::move(after)));
  work.mapped().pipeline.reset();
}

void ScreenRecorder::run(const recording::DropPipeline& effect) { dropPipeline(effect.id, effect.keepFile); }

void ScreenRecorder::run(const recording::OfferTrim& effect) {
  if (!m_trim || !m_trim(effect.file, effect.length)) {
    tellSaved();
  }
}

void ScreenRecorder::tellSaved() {
  if (auto untold = std::exchange(m_untold, std::nullopt); untold.has_value()) {
    tellOnDisk(std::move(untold->text), std::move(untold->file));
  }
}

void ScreenRecorder::tellOnDisk(std::string text, std::string file) {
  andromeda::runFileOpAsync(
      [file] {
        return andromeda::syncPublishedPath(file)
            && andromeda::syncPublishedPath(std::filesystem::path(file).parent_path());
      },
      [this, alive = std::weak_ptr<const void>(m_alive), text = std::move(text), file](bool ok) {
        if (alive.expired()) {
          return;
        }
        if (ok) {
          (void)m_notifications.addInternal(savedFileNotice(i18n::tr("recording.saved"), text, file));
          return;
        }
        kLog.warn("a recording is not on the disk: {}", file);
        (void)m_notifications.addInternal(
            {.appName = kShellNotificationAppName,
             .summary = i18n::tr("recording.failed"),
             .body = i18n::tr("recording.not-on-disk", "file", file),
             .target = NoticeTarget::Nothing{}}
        );
      }
  );
}

void ScreenRecorder::run(const recording::StartExport& effect) {
  if (m_untold.has_value() && m_untold->file == effect.file) {
    m_exportUntold[effect.id] = std::move(*m_untold);
    m_untold.reset();
  }
  std::filesystem::path to = effect.file;
  if (effect.format == recording::ExportFormat::Gif) {
    to.replace_extension(".gif");
  }
  auto& saving = m_exports[effect.id];
  saving = std::make_unique<RecordingExport>(RecordingExport::Setup{
      .id = effect.id, .from = effect.file, .to = unused(to), .range = effect.range, .format = effect.format
  });
  if (const std::string error = saving->start(); !error.empty()) {
    handle(recording::ExportFailed{.id = effect.id, .reason = error});
  }
}

void ScreenRecorder::run(const recording::StopExport& effect) {
  m_exportUntold.erase(effect.id);
  if (auto saving = m_exports.extract(effect.id); !saving.empty()) {
    const std::string file = saving.mapped()->file();
    saving.mapped().reset();
    removeFile(file);
  }
}

void ScreenRecorder::run(const recording::TellExport& effect) {
  if (!effect.file.empty()) {
    m_exportUntold.erase(effect.id);
    m_exports.erase(effect.id);
    kLog.info("part of a recording saved to {}", effect.file);
    tellOnDisk(effect.file, effect.file);
    return;
  }
  auto fullSaved = m_exportUntold.extract(effect.id);
  run(recording::StopExport{effect.id});
  kLog.warn("saving a part of a recording failed: {}", effect.reason);
  (void)m_notifications.addInternal(
      {.appName = kShellNotificationAppName,
       .summary = i18n::tr("recording.export-failed"),
       .body = effect.reason,
       .target = NoticeTarget::Nothing{}}
  );
  if (!fullSaved.empty()) {
    tellOnDisk(std::move(fullSaved.mapped().text), std::move(fullSaved.mapped().file));
  }
}

void ScreenRecorder::run(const recording::TellUser& effect) {
  if (const auto* saved = std::get_if<recording::Saved>(&effect.outcome)) {
    bool opus = false;
    if (const RecordingPipeline* done = pipeline(saved->id); done != nullptr) {
      opus = done->opusSound();
      if (done->droppedPictures() > 0) {
        kLog.warn("{} pictures were left out: the encoder was late", done->droppedPictures());
      }
    }
    dropPipeline(saved->id, true);
    if (!saved->reason.empty()) {
      kLog.warn("the recording ended early: {}", saved->reason);
    }
    kLog.info("recording saved to {}", saved->file);
    m_untold = Untold{
        .file = saved->file,
        .text = opus ? i18n::tr("recording.saved-opus", "file", saved->file) : saved->file,
    };
    // After Stop the offer to shorten it follows.
    if (saved->ending != recording::Ending::Stopped) {
      tellSaved();
    }
    return;
  }
  const auto& failed = std::get<recording::Failed>(effect.outcome);
  dropPipeline(failed.id, true);
  // Without a reason it was cancelled.
  if (!failed.reason.empty()) {
    kLog.warn("recording failed: {}", failed.reason);
    const bool sourceGone =
        failed.ending == recording::Ending::WindowClosed || failed.ending == recording::Ending::ScreenRemoved;
    const std::string text = sourceGone                ? i18n::tr("recording.source-gone")
        : failed.ending == recording::Ending::DiskFull ? i18n::tr("recording.disk-full")
                                                       : failed.reason;
    (void)m_notifications.addInternal(
        {.appName = kShellNotificationAppName,
         .summary = i18n::tr("recording.failed"),
         .body = text,
         .target = NoticeTarget::Nothing{}}
    );
  }
}

void ScreenRecorder::run(const recording::TellSoundLost& effect) {
  kLog.warn("recording without {}: {}", names(effect.sound), effect.reason);
}

RecordingPipeline* ScreenRecorder::pipeline(Id id) const {
  const auto work = m_work.find(id);
  return work != m_work.end() ? work->second.pipeline.get() : nullptr;
}

// ---- event loop
// ------------------------------------------------------------------------------------------------------

int ScreenRecorder::pollTimeoutMs() const {
  std::optional<Time> next;
  const auto by = [&](Time at) { next = std::min(next.value_or(at), at); };
  for (const auto& [id, work] : m_work) {
    if (work.deadline.has_value()) {
      by(*work.deadline);
    }
  }
  if (std::holds_alternative<recording::Running>(m_state.phase)) {
    by(m_nextDiskCheck);
  }
  if (!next.has_value()) {
    return -1;
  }
  const auto left = std::chrono::ceil<std::chrono::milliseconds>(*next - now()).count();
  return static_cast<int>(std::max<std::int64_t>(0, left));
}

void ScreenRecorder::doAddPollFds(std::vector<pollfd>& fds) {
  for (const auto& [id, work] : m_work) {
    if (work.pipeline != nullptr && work.pipeline->pollFd() >= 0) {
      fds.push_back({.fd = work.pipeline->pollFd(), .events = POLLIN, .revents = 0});
    }
  }
  for (const auto& [id, saving] : m_exports) {
    if (saving->pollFd() >= 0) {
      fds.push_back({.fd = saving->pollFd(), .events = POLLIN, .revents = 0});
    }
  }
}

void ScreenRecorder::dispatch(const std::vector<pollfd>& /*fds*/, std::size_t /*startIdx*/) {
  // An event may end a recording and take its pipeline away, so they are collected first.
  std::vector<recording::Event> events;
  for (auto& [id, work] : m_work) {
    if (work.pipeline != nullptr) {
      std::ranges::move(work.pipeline->dispatch(), std::back_inserter(events));
    }
  }
  for (auto& [id, saving] : m_exports) {
    std::ranges::move(saving->dispatch(), std::back_inserter(events));
  }
  const Time time = now();
  for (auto& [id, work] : m_work) {
    if (!work.deadline.has_value() || time < *work.deadline) {
      continue;
    }
    work.deadline.reset();
    if (std::ranges::contains(m_state.finishing, id, &recording::Finishing::id)) {
      events.emplace_back(recording::EndTooLate{.id = id, .file = work.pipeline->file()});
    } else {
      const char* reason = work.pipeline != nullptr ? "no picture came" : "the portal did not answer";
      events.emplace_back(recording::StartFailed{.id = id, .reason = reason});
    }
  }
  for (const recording::Event& event : events) {
    handle(event);
  }
  std::erase_if(m_tearingDown, [](const std::future<void>& done) {
    return !done.valid() || done.wait_for(0s) == std::future_status::ready;
  });
  checkDisk(time);
}

void ScreenRecorder::checkDisk(Time time) {
  if (!std::holds_alternative<recording::Running>(m_state.phase) || time < m_nextDiskCheck) {
    return;
  }
  m_nextDiskCheck = time + kDiskEvery;
  if (const auto room = freeBytes(recording::folder()); room.has_value() && *room < kDiskRoom) {
    kLog.warn("the disk is almost full: the recording ends");
    handle(recording::DiskLow{now()});
  }
}
