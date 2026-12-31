#include "provider/late_replies.h"

#include "core/event_time.h"
#include "core/log.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "model/model_context.h"
#include "protocols/xdg_dirs.h"
#include "view/view.h"
#include "view/windows.h"
#include "wlr.h"

#include <algorithm>
#include <cstdlib>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <limits>
#include <unistd.h>
#include <utility>

extern "C" {
#include <wlr/types/wlr_capture_copy.h>
}

namespace andromeda {

  namespace {
    constexpr Logger kLog("provider");
    // How long a window must rest after a change before a wait answers: longer than a fast animation's frame gap.
    constexpr uint64_t kQuietMs = 200;
    constexpr uint64_t kUntakenMs = 10'000;

    View* windowOf(const ModelContext& model, std::string_view identifier) {
      for (const auto& view : model.windows.all()) {
        if (view->mapped() && view->extForeignIdentifier() == identifier) {
          return view.get();
        }
      }
      return nullptr;
    }

    idl::Error gone(std::string_view example) {
      return {idl::ErrorCode::NotFound, "the window closed", "list the windows again", std::string(example)};
    }

    int timerMs(uint64_t now, uint64_t at) {
      return static_cast<int>(std::clamp<uint64_t>(at > now ? at - now : 0, 1, std::numeric_limits<int>::max()));
    }
  } // namespace

  std::expected<idl::WindowChanges, idl::Error>
  observeWindow(const ModelContext& model, View& view, uint64_t since, std::string_view example) {
    if (model.session.locked() || view.captureBlocked()) {
      return std::unexpected(idl::Error{
          idl::ErrorCode::PermissionDenied, "this window cannot be observed now",
          "the screen is locked, or the window is kept out of captures", std::string(example)
      });
    }
    const View::ChangeReport report = view.observeChanges(since);
    idl::WindowChanges out{
        .rev = static_cast<int64_t>(report.changes.rev),
        .width = static_cast<uint32_t>(report.width),
        .height = static_cast<uint32_t>(report.height),
        .whole = report.changes.whole,
        .areas = {},
        .popups = {},
        .quiet_ms = report.quietMs,
    };
    for (const agent::Rect& area : report.changes.rects) {
      out.areas.push_back({
          .x = static_cast<uint32_t>(area.x),
          .y = static_cast<uint32_t>(area.y),
          .width = static_cast<uint32_t>(area.width),
          .height = static_cast<uint32_t>(area.height),
      });
    }
    for (const View::ChangeReport::Popup& popup : report.popups) {
      out.popups.push_back({
          .x = popup.box.x,
          .y = popup.box.y,
          .width = static_cast<uint32_t>(popup.box.width),
          .height = static_cast<uint32_t>(popup.box.height),
          .changed = popup.changed,
      });
    }
    return out;
  }

  ChangeWaits::~ChangeWaits() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void ChangeWaits::add(const View& view, uint64_t since, uint32_t waitMs, idl::Reply reply) {
    if (m_timer == nullptr) {
      m_timer = wl_event_loop_add_timer(wl_display_get_event_loop(m_model.device.display()), onTimer, this);
    }
    if (m_timer == nullptr) {
      reply(std::unexpected(idl::Error{idl::ErrorCode::Unavailable, "no timer for the wait", "call without wait_ms", ""}));
      return;
    }
    m_waits.push_back({
        .window = view.extForeignIdentifier(),
        .since = since,
        .deadlineMs = monotonicNowMsec() + waitMs,
        .reply = std::move(reply),
    });
    settle();
  }

  void ChangeWaits::windowChanged(const View& view) {
    if (m_waits.empty()) {
      return;
    }
    // From the timer: the change is reported from inside a commit.
    if (std::ranges::contains(m_waits, std::string_view(view.extForeignIdentifier()), &Wait::window)) {
      wl_event_source_timer_update(m_timer, 1);
    }
  }

  int ChangeWaits::onTimer(void* data) {
    static_cast<ChangeWaits*>(data)->settle();
    return 0;
  }

  void ChangeWaits::settle() {
    const uint64_t now = monotonicNowMsec();
    uint64_t next = std::numeric_limits<uint64_t>::max();
    std::vector<std::pair<idl::Reply, idl::Outcome>> done;
    std::erase_if(m_waits, [&](Wait& wait) {
      View* view = windowOf(m_model, wait.window);
      auto changes = view != nullptr
          ? observeWindow(m_model, *view, wait.since, idl::window_changes::kExample)
          : std::unexpected(gone(idl::window_changes::kExample));
      if (changes && now < wait.deadlineMs) {
        const bool changed = static_cast<uint64_t>(changes->rev) != wait.since;
        if (!changed || changes->quiet_ms < kQuietMs) {
          next = std::min(next, changed ? std::min(wait.deadlineMs, now + kQuietMs - changes->quiet_ms) : wait.deadlineMs);
          return false;
        }
      }
      done.emplace_back(
          std::move(wait.reply),
          changes ? idl::Outcome(idl::write(*changes)) : idl::Outcome(std::unexpected(std::move(changes.error())))
      );
      return true;
    });
    wl_event_source_timer_update(m_timer, m_waits.empty() ? 0 : timerMs(now, next));
    for (auto& [reply, outcome] : done) {
      reply(std::move(outcome));
    }
  }

  struct WindowPictures::Job {
    Job() = default;
    ~Job() {
      wlr_capture_copy_cancel(&copy);
      if (!path.empty()) {
        unlink(path.c_str());
      }
    }
    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;

    WindowPictures* owner = nullptr;
    std::string window;
    LockedBuffer source;
    LockedBuffer destination;
    capture_copy copy{};
    // Empty once the reader has it.
    std::string path;
    idl::WindowPicture picture;
    idl::Reply reply;
    bool finished = false;
  };

  WindowPictures::WindowPictures(const ModelContext& model) : m_model(model) {}

  WindowPictures::~WindowPictures() {
    if (m_finishedIdle != nullptr) {
      wl_event_source_remove(m_finishedIdle);
    }
    if (m_expiry != nullptr) {
      wl_event_source_remove(m_expiry);
    }
    for (const Handed& handed : m_handed) {
      unlink(handed.path.c_str());
    }
  }

  void WindowPictures::take(View& view, uint64_t since, idl::Reply reply) {
    constexpr std::string_view example = idl::window_capture::kExample;
    const auto fail = [&](std::string message) {
      kLog.error("window capture: {}", message);
      reply(std::unexpected(idl::Error{idl::ErrorCode::Unavailable, std::move(message), "try again", std::string(example)}));
    };
    auto changes = observeWindow(m_model, view, since, example);
    if (!changes) {
      reply(std::unexpected(std::move(changes.error())));
      return;
    }
    wlr_scene_tree* tree = view.captureTree();
    if (tree == nullptr) {
      fail("the window has nothing to draw");
      return;
    }
    wl_event_loop* loop = wl_display_get_event_loop(m_model.device.display());
    wlr_box extents{};
    auto job = std::make_unique<Job>();
    job->owner = this;
    job->window = view.extForeignIdentifier();
    job->source.reset(andromedafx_scene_node_render(
        &tree->node, 1.0F, DRM_FORMAT_ARGB8888, loop, m_model.device.allocator(), m_model.device.renderer(), &extents
    ));
    if (job->source == nullptr) {
      fail("drawing the window failed");
      return;
    }
    std::string path = xdg::runtimeDir() + "/andromeda-capture-XXXXXX";
    const int fd = mkostemp(path.data(), O_CLOEXEC);
    if (fd < 0) {
      fail("no file for the picture");
      return;
    }
    job->path = std::move(path);
    const int width = job->source->width;
    const int height = job->source->height;
    job->destination = allocateShared(fd, width, height, DRM_FORMAT_ARGB8888);
    if (job->destination == nullptr) {
      fail("no memory for the picture");
      return;
    }
    const wlr_box content = view.committedContentBox();
    const char* title = view.title();
    job->picture = {
        .changes = std::move(*changes),
        .path = job->path,
        .width = static_cast<uint32_t>(width),
        .height = static_cast<uint32_t>(height),
        .stride = static_cast<uint32_t>(width) * 4,
        .scale = 1.0,
        .x = extents.x - content.x,
        .y = extents.y - content.y,
        .pid = static_cast<uint32_t>(std::max<pid_t>(view.pid(), 0)),
        .title = title != nullptr ? title : "",
    };
    job->reply = std::move(reply);
    Job& started = *m_jobs.emplace_back(std::move(job));
    // It can finish inside the call.
    wlr_capture_copy_start(
        &started.copy, m_model.device.renderer(), started.source.get(), started.destination.get(), nullptr, true, nullptr,
        &WindowPictures::onCopied, &started
    );
  }

  void WindowPictures::onCopied(void* data, bool ok) {
    Job& job = *static_cast<Job*>(data);
    WindowPictures& self = *job.owner;
    wl_event_loop* loop = wl_display_get_event_loop(self.m_model.device.display());
    job.finished = true;
    if (self.m_finishedIdle == nullptr) {
      self.m_finishedIdle = wl_event_loop_add_idle(loop, dropFinished, &self);
    }
    if (self.m_expiry == nullptr) {
      self.m_expiry = wl_event_loop_add_timer(loop, onExpiry, &self);
    }
    const idl::Reply reply = std::move(job.reply);
    // The screen can lock, or the window turn secure, while the pixels are on their way.
    const View* view = windowOf(self.m_model, job.window);
    if (!ok || self.m_expiry == nullptr || self.m_model.session.locked() || view == nullptr || view->captureBlocked()) {
      reply(std::unexpected(idl::Error{
          idl::ErrorCode::Unavailable, "reading the picture back failed", "try again",
          std::string(idl::window_capture::kExample)
      }));
      return;
    }
    self.m_handed.push_back({.path = std::exchange(job.path, {}), .expiresMs = monotonicNowMsec() + kUntakenMs});
    self.expire();
    reply(idl::write(job.picture));
  }

  void WindowPictures::dropFinished(void* data) {
    auto& self = *static_cast<WindowPictures*>(data);
    self.m_finishedIdle = nullptr;
    std::erase_if(self.m_jobs, [](const auto& job) { return job->finished; });
  }

  int WindowPictures::onExpiry(void* data) {
    static_cast<WindowPictures*>(data)->expire();
    return 0;
  }

  void WindowPictures::expire() {
    const uint64_t now = monotonicNowMsec();
    std::erase_if(m_handed, [now](const Handed& handed) {
      if (handed.expiresMs > now) {
        return false;
      }
      unlink(handed.path.c_str());
      return true;
    });
    wl_event_source_timer_update(m_expiry, m_handed.empty() ? 0 : timerMs(now, m_handed.front().expiresMs));
  }

} // namespace andromeda
