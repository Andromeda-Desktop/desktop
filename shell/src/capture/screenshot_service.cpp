#include "capture/screenshot_service.h"

#include "cli/help.h"
#include "cli/parse.h"
#include "cli/schema.h"
#include "cli/schema_msg.h"
#include "clipboard/clipboard_service.h"
#include "compositors/compositor_platform.h"
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "config/schema/ranges.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/input/key_chord.h"
#include "core/input/key_modifiers.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/process/process.h"
#include "dbus/file_manager1.h"
#include "hooks/legacy_env.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "net/url_open.h"
#include "notification/notification.h"
#include "notification/notification_manager.h"
#include "pipewire/sound_player.h"
#include "protocols/async_file_writer.h"
#include "render/core/image_encoder.h"
#include "render/core/image_file_loader.h"
#include "render/render_context.h"
#include "shell/panel/panel_manager.h"
#include "time/time_format.h"
#include "util/file_utils.h"
#include "util/string_utils.h"
#include "wayland/wayland_seat.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <expected>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <glib.h>
#include <sstream>
#include <unistd.h>
#include <utility>
namespace capture {

  struct CaptureSettings {
    ScreenshotService::OutputOptions options;
  };

} // namespace capture

namespace {

  constexpr Logger kLog("screenshot");
  constexpr const char* kScreenshotPathEnv = "ANDROMEDA_SCREENSHOT_PATH";
  constexpr const char* kStateOwner = "screenshot";
  constexpr const char* kLastRegionKey = "last_region";

  [[nodiscard]] std::string_view screenshotExtension(ScreenshotFormat format) {
    switch (format) {
    case ScreenshotFormat::Png:
      return ".png";
    case ScreenshotFormat::Jpeg:
      return ".jpg";
    case ScreenshotFormat::Webp:
      return ".webp";
    case ScreenshotFormat::Jxl:
      return ".jxl";
    }
    return ".png";
  }

  [[nodiscard]] std::vector<std::uint8_t>
  encodeScreenshotFile(const ScreencopyImage& image, ScreenshotFormat format, int quality, std::string* errorOut) {
    switch (format) {
    case ScreenshotFormat::Png:
      return encodePng(image.rgba.data(), image.width, image.height, errorOut);
    case ScreenshotFormat::Jpeg:
      return encodeJpeg(image.rgba.data(), image.width, image.height, quality, errorOut);
    case ScreenshotFormat::Webp:
      return encodeWebp(image.rgba.data(), image.width, image.height, quality, errorOut);
    case ScreenshotFormat::Jxl:
      return encodeJxl(image.rgba.data(), image.width, image.height, quality, errorOut);
    }
    return {};
  }

  [[nodiscard]] std::optional<std::int32_t> parseScreenshotQuality(std::string_view text) {
    std::int32_t value = 0;
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    const auto& range = noctalia::config::schema::kScreenshotQualityRange;
    if (result.ec != std::errc{} || result.ptr != end || value < *range.min || value > *range.max) {
      return std::nullopt;
    }
    return value;
  }

  [[nodiscard]] std::string encodeRegion(const LogicalRect& region) {
    return std::format("{},{},{},{}", region.x, region.y, region.width, region.height);
  }

  [[nodiscard]] std::optional<LogicalRect> parseRegion(std::string_view text) {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    std::istringstream input{std::string(text)};
    char firstSeparator = 0;
    char secondSeparator = 0;
    char thirdSeparator = 0;
    if (!(input >> x >> firstSeparator >> y >> secondSeparator >> width >> thirdSeparator >> height)
        || firstSeparator != ','
        || secondSeparator != ','
        || thirdSeparator != ',') {
      return std::nullopt;
    }
    if (width < 2 || height < 2) {
      return std::nullopt;
    }
    return LogicalRect{.x = x, .y = y, .width = width, .height = height};
  }

  [[nodiscard]] std::string_view defaultFilenamePattern() { return "screenshot_%Y%m%d_%H%M%S"; }
  [[nodiscard]] std::string primaryKeybindLabel(const std::vector<KeyChord>& configured, KeybindAction action) {
    if (!configured.empty()) {
      return keyChordDisplayLabel(configured.front());
    }
    const auto defaults = defaultKeybindSet(action);
    return defaults.empty() ? std::string{} : keyChordDisplayLabel(defaults.front());
  }

  [[nodiscard]] std::string
  formatFilenameStem(std::string_view pattern, const std::string& labelBase, int suffix, bool appendModeSuffix) {
    const auto now = std::chrono::system_clock::now();
    const auto unixSeconds = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    const std::string_view resolvedPattern = pattern.empty() ? defaultFilenamePattern() : pattern;
    std::string stem = formatLocalUnixTime(unixSeconds, resolvedPattern);
    if (stem.empty()) {
      stem = "screenshot";
    }

    if (suffix > 0) {
      stem += '-';
      stem += std::to_string(suffix);
    }
    if (appendModeSuffix && labelBase != "screenshot") {
      stem += '-';
      stem += labelBase;
    }
    return stem;
  }

  [[nodiscard]] bool pipes(const ScreenshotService::OutputOptions& options) {
    return options.pipeToCommand && !options.pipeCommand.empty();
  }

  [[nodiscard]] bool hasAnyOutput(const ScreenshotService::OutputOptions& options) {
    return options.saveToFile || options.copyToClipboard || pipes(options);
  }

  [[nodiscard]] bool needsScreenshotPath(const ScreenshotService::OutputOptions& options) {
    return options.saveToFile || pipes(options);
  }

  [[nodiscard]] std::expected<ScreencopyImage, std::string> loadImageForMarkUp(const std::string& path) {
    auto loaded = loadImageFile(path);
    if (!loaded) {
      return std::unexpected(loaded.error());
    }
    if (loaded->width <= 0 || loaded->height <= 0) {
      return std::unexpected("image has no pixels");
    }
    return ScreencopyImage{.width = loaded->width, .height = loaded->height, .rgba = std::move(loaded->rgba)};
  }

  [[nodiscard]] const WaylandOutput* findOutput(const ShellWaylandConnection& wayland, wl_output* output) {
    for (const auto& entry : wayland.outputs()) {
      if (entry.output == output) {
        return &entry;
      }
    }
    return nullptr;
  }

  void pipePngToCommandAsync(
      std::string command, const std::vector<std::uint8_t>& png,
      const std::optional<std::filesystem::path>& screenshotPath
  ) {
    if (command.empty() || png.empty()) {
      return;
    }
    process::RunOptions options;
    options.stdinData = std::string(reinterpret_cast<const char*>(png.data()), png.size());
    options.maxOutputBytes = 0;
    const std::optional<std::string> pathValue =
        screenshotPath.has_value() ? std::optional<std::string>(screenshotPath->string()) : std::nullopt;
    options.env.push_back({kScreenshotPathEnv, pathValue});
    options.env.push_back({hook_env::legacy(kScreenshotPathEnv, "")->first, pathValue});
    process::RunCallbacks callbacks{.onExit = [](process::RunResult result) {
      if (result.exitCode != 0 || result.timedOut) {
        kLog.warn("screenshot pipe: command exited with code {}", result.exitCode);
      }
    }};
    const std::vector<std::string> argv = screenshotPipeArgv(command);
    if (argv.empty()) {
      kLog.warn("screenshot pipe: cannot parse pipe_command");
      return;
    }
    if (!process::runAsync(argv, std::move(callbacks), std::move(options))) {
      kLog.warn("screenshot pipe: failed to start command");
    }
  }

  [[nodiscard]] std::vector<wl_output*> validOutputs(const ShellWaylandConnection& wayland) {
    std::vector<wl_output*> outputs;
    for (const auto& output : wayland.outputs()) {
      if (output.output != nullptr && output.logicalWidth > 0 && output.logicalHeight > 0) {
        outputs.push_back(output.output);
      }
    }
    return outputs;
  }

  [[nodiscard]] std::expected<wl_output*, std::string>
  resolveOutputSelector(const ShellWaylandConnection& wayland, std::string_view selector) {
    const std::string token = StringUtils::trim(selector);
    if (token.empty()) {
      return std::unexpected("error: empty monitor selector\n");
    }

    std::vector<wl_output*> matches;
    std::vector<std::string> knownOutputs;
    for (const auto& output : wayland.outputs()) {
      if (output.output == nullptr || output.logicalWidth <= 0 || output.logicalHeight <= 0) {
        continue;
      }
      if (!output.connectorName.empty()) {
        knownOutputs.push_back(output.connectorName);
      }
      if (outputMatchesSelector(token, output)) {
        matches.push_back(output.output);
      }
    }

    std::ranges::sort(knownOutputs);
    knownOutputs.erase(std::ranges::unique(knownOutputs).begin(), knownOutputs.end());
    std::ranges::sort(matches, [](wl_output* a, wl_output* b) {
      return reinterpret_cast<std::uintptr_t>(a) < reinterpret_cast<std::uintptr_t>(b);
    });
    matches.erase(std::ranges::unique(matches).begin(), matches.end());

    if (matches.empty()) {
      std::string error = "error: unknown monitor selector \"" + token + "\"";
      if (!knownOutputs.empty()) {
        error += " (available: " + StringUtils::join(knownOutputs, ", ") + ")";
      }
      error += '\n';
      return std::unexpected(std::move(error));
    }
    if (matches.size() > 1) {
      std::vector<std::string> matchNames;
      matchNames.reserve(matches.size());
      for (wl_output* output : matches) {
        if (const auto* entry = findOutput(wayland, output); entry != nullptr && !entry->connectorName.empty()) {
          matchNames.push_back(entry->connectorName);
        }
      }
      return std::unexpected(
          "error: monitor selector \""
          + token
          + "\" matched multiple outputs: "
          + StringUtils::join(matchNames, ", ")
          + "\n"
      );
    }

    return matches.front();
  }

  [[nodiscard]] capture::CaptureJob
  makeJob(const ScreenshotService::OutputOptions& options, std::function<void(bool)> done) {
    return {
        .outputs = {.clipboard = options.copyToClipboard, .file = options.saveToFile, .editor = options.annotate},
        .pointer = options.showCursor,
        .settings = std::make_shared<const capture::CaptureSettings>(capture::CaptureSettings{options}),
        .path = std::nullopt,
        .done = std::move(done),
    };
  }

  // The job's options as its session left them: the overlay's choice can change where the picture goes.
  [[nodiscard]] ScreenshotService::OutputOptions optionsOf(const capture::CaptureJob& job) {
    ScreenshotService::OutputOptions options = job.settings->options;
    options.copyToClipboard = job.outputs.clipboard;
    options.saveToFile = job.outputs.file;
    options.annotate = job.outputs.editor;
    return options;
  }

  // The places that Options offers for saving: the usual folders that exist, and the one in use.
  [[nodiscard]] std::vector<capture::FolderChoice> saveFolders(const std::string& current) {
    // One spelling for each folder, however the setting writes it.
    const auto plain = [](const std::filesystem::path& path) {
      const std::filesystem::path clean = path.lexically_normal();
      return clean.has_filename() ? clean : clean.parent_path();
    };
    const std::filesystem::path pictures = plain(FileUtils::defaultPicturesDirectory());
    const std::filesystem::path used = current.empty() ? pictures : plain(FileUtils::expandUserPath(current));
    std::vector<std::filesystem::path> offered{pictures / "Screenshots"};
    for (const GUserDirectory kind : {G_USER_DIRECTORY_DESKTOP, G_USER_DIRECTORY_DOCUMENTS, G_USER_DIRECTORY_DOWNLOAD}) {
      if (const char* dir = g_get_user_special_dir(kind); dir != nullptr) {
        offered.push_back(plain(dir));
      }
    }
    if (std::ranges::find(offered, used) == offered.end()) {
      offered.insert(offered.begin(), used);
    }
    // The folder in use keeps the words that the setting has, so that it shows as the chosen one.
    const auto choice = [&](const std::filesystem::path& path, std::string otherwise) {
      return capture::FolderChoice{
          .label = path.has_filename() ? path.filename().string() : path.string(),
          .path = path == used ? current : std::move(otherwise)
      };
    };
    std::vector<capture::FolderChoice> folders{choice(pictures, {})};
    std::vector<std::filesystem::path> listed{pictures};
    for (const std::filesystem::path& path : offered) {
      std::error_code ec;
      if (std::ranges::find(listed, path) != listed.end()
          || (path != used && !std::filesystem::is_directory(path, ec))) {
        continue;
      }
      listed.push_back(path);
      folders.push_back(choice(path, path.string()));
    }
    return folders;
  }

  [[nodiscard]] std::optional<std::string_view> callerCwdOf(const IpcService& ipc) {
    const auto& cwd = ipc.callerCwd();
    return cwd.has_value() ? std::optional<std::string_view>{*cwd} : std::nullopt;
  }

  struct ScreenshotBoolFlag {
    std::string_view on;
    std::string_view off;
    bool ScreenshotService::OutputOptions::* field;
  };

  constexpr std::array kScreenshotBoolFlags{
      ScreenshotBoolFlag{"--save-to-file", "--no-save-to-file", &ScreenshotService::OutputOptions::saveToFile},
      ScreenshotBoolFlag{
          "--copy-to-clipboard", "--no-copy-to-clipboard", &ScreenshotService::OutputOptions::copyToClipboard
      },
      ScreenshotBoolFlag{"--pipe-to-command", "--no-pipe-to-command", &ScreenshotService::OutputOptions::pipeToCommand},
      ScreenshotBoolFlag{"--confirm-region", "--no-confirm-region", &ScreenshotService::OutputOptions::confirmRegion},
      ScreenshotBoolFlag{
          "--remember-last-region", "--no-remember-last-region", &ScreenshotService::OutputOptions::rememberLastRegion
      },
      ScreenshotBoolFlag{"--show-cursor", "--no-show-cursor", &ScreenshotService::OutputOptions::showCursor},
      ScreenshotBoolFlag{"--annotate", "--no-annotate", &ScreenshotService::OutputOptions::annotate},
      ScreenshotBoolFlag{
          "--skip-annotate-on-copy-save", "--no-skip-annotate-on-copy-save",
          &ScreenshotService::OutputOptions::skipAnnotateOnCopySave
      },
      ScreenshotBoolFlag{
          "--append-mode-suffix", "--no-append-mode-suffix", &ScreenshotService::OutputOptions::appendModeSuffix
      },
  };

} // namespace

std::expected<ScreenshotIpcRequest, std::string> parseScreenshotIpcRequest(
    const noctalia::cli::Command& command, std::string_view args, ScreenshotService::OutputOptions base,
    std::optional<std::string_view> callerCwd
) {
  auto tokens = StringUtils::splitShellWords(args);
  if (!tokens) {
    return std::unexpected("error: unterminated quote in arguments\n");
  }
  // ParsedArgs holds views into `tokens`, which therefore outlives it.
  std::vector<char*> pointers;
  pointers.reserve(tokens->size());
  for (std::string& token : *tokens) {
    pointers.push_back(token.data());
  }
  const auto parsed = noctalia::cli::parseArgs(command, pointers);
  if (!parsed) {
    return std::unexpected(parsed.error() + "\n");
  }
  if (parsed->helpRequested) {
    return std::unexpected(noctalia::cli::renderHelp(command, "andromeda-shell msg " + std::string(command.name)));
  }

  for (const ScreenshotBoolFlag& flag : kScreenshotBoolFlags) {
    const bool on = parsed->has(flag.on);
    const bool off = parsed->has(flag.off);
    if (on && off) {
      return std::unexpected(std::format("error: {} and {} cannot be combined\n", flag.on, flag.off));
    }
    if (on || off) {
      base.*flag.field = on;
    }
  }
  if (parsed->has("--pipe-command")) {
    base.pipeCommand = parsed->value("--pipe-command");
  }
  if (parsed->has("--filename-pattern")) {
    base.filenamePattern = parsed->value("--filename-pattern");
  }
  if (parsed->has("--directory")) {
    const std::string_view directory = parsed->value("--directory");
    base.directory = directory.empty() ? std::string() : FileUtils::resolvePath(directory, callerCwd).string();
  }
  if (parsed->has("--format")) {
    const std::string_view format = parsed->value("--format");
    const auto value = enumFromKey(kScreenshotFormats, format);
    if (!value) {
      return std::unexpected(std::format("error: invalid value '{}' for --format\n", format));
    }
    base.format = *value;
  }
  if (parsed->has("--quality")) {
    const std::string_view quality = parsed->value("--quality");
    const auto value = parseScreenshotQuality(quality);
    if (!value) {
      return std::unexpected(std::format("error: invalid value '{}' for --quality (expected 1 to 100)\n", quality));
    }
    base.quality = *value;
  }

  return ScreenshotIpcRequest{.options = std::move(base), .target = parsed->joinedRemaining};
}

ScreenshotService::ScreenshotService(
    ShellWaylandConnection& wayland, CompositorPlatform& platform, ConfigService& configService,
    NotificationManager& notifications, ClipboardService* clipboard
)
    : m_wayland(wayland), m_platform(platform), m_notifications(notifications), m_configService(configService),
      m_clipboard(clipboard), m_fileManager(std::make_unique<FileManager1>(nullptr)),
      m_preview(
          wayland, platform, configService,
          capture::CapturePreviewUi::Actions{
              .copy = [this](capture::CapturePreviewUi::PictureSource source) { copyFromPreview(std::move(source)); },
              .edit = [this](capture::CapturePreviewUi::PictureSource source) { editFromPreview(std::move(source)); },
              .notifyError = [this](std::string message) { notifyError(message); },
          }
      ),
      m_stillPort(wayland, [] { return PanelManager::instance().renderContext(); }), m_capture(
                                                                                         capture::CapturePorts{
                                                                                             .still = m_stillPort,
                                                                                             .page = *this,
                                                                                             .overlay = *this,
                                                                                             .clipboard = *this,
                                                                                             .encoder = *this,
                                                                                             .files = *this,
                                                                                             .shell = *this,
                                                                                         }
                                                                                     ) {
  m_notifications.addInternalActionCallback(
      [this](uint32_t id, const std::string& action, const std::string& token, const std::string& /*sender*/) {
        if (auto node = m_unfinished.extract(id)) {
          node.mapped()();
          return;
        }
        const auto it = m_savedNotifications.find(id);
        if (it == m_savedNotifications.end()) {
          return;
        }
        if (action == "open") {
          (void)net::openFile(it->second.string(), token);
        } else if (action == "reveal") {
          m_fileManager->showItem(it->second, token);
        }
      }
  );
  m_notifications.addCloseObserver([this](uint32_t id, CloseReason /*reason*/, const std::string& /*sender*/) {
    m_savedNotifications.erase(id);
    m_unfinished.erase(id);
  });
}

void ScreenshotService::setSessionBus(SessionBus* bus) {
  m_fileManager = std::make_unique<FileManager1>(bus);
  m_markup = bus == nullptr ? nullptr : std::make_unique<capture::MarkupClient>(*bus);
}

ScreenshotService::~ScreenshotService() = default;

void ScreenshotService::rememberRegion(const LogicalRect& region) {
  if (region.width < 2 || region.height < 2) {
    return;
  }
  (void)m_configService.setStateString(kStateOwner, kLastRegionKey, encodeRegion(region));
}

std::optional<LogicalRect> ScreenshotService::loadRememberedRegion() const {
  const auto text = m_configService.stateString(kStateOwner, kLastRegionKey);
  if (!text.has_value()) {
    return std::nullopt;
  }
  auto region = parseRegion(*text);
  if (!region.has_value()) {
    return std::nullopt;
  }
  const bool onAScreen = std::ranges::any_of(m_wayland.outputs(), [&](const WaylandOutput& out) {
    return out.output != nullptr
        && region->x < out.logicalX + out.logicalWidth
        && out.logicalX < region->x + region->width
        && region->y < out.logicalY + out.logicalHeight
        && out.logicalY < region->y + region->height;
  });
  return onAScreen ? region : std::nullopt;
}

bool ScreenshotService::available() const noexcept { return m_wayland.hasScreencopy() && m_wayland.shm() != nullptr; }

std::optional<capture_session::SessionId> ScreenshotService::unpickedSession() const noexcept {
  const auto& phase = m_capture.state().phase;
  if (const auto* stilling = std::get_if<capture_session::Stilling>(&phase)) {
    return stilling->session;
  }
  if (const auto* selecting = std::get_if<capture_session::Selecting>(&phase)) {
    return selecting->session;
  }
  if (const auto* counting = std::get_if<capture_session::Counting>(&phase)) {
    return counting->session;
  }
  return std::nullopt;
}

void ScreenshotService::onOutputChange() {
  m_stillPort.outputsChanged();
  m_preview.onOutputChange();
  // The overlay can have new surfaces: the still draws over its picture only what it was told about.
  if (m_overlay != nullptr && m_overlay->onOutputChange() && m_overlayStill != nullptr) {
    for (wl_surface* surface : m_overlay->surfaces()) {
      m_overlayStill->addOverlay(surface);
    }
  }
  if (m_countdown != nullptr) {
    m_countdown->onOutputChange();
  }
  if (m_page != nullptr) {
    m_page->outputsChanged();
  }
}

void ScreenshotService::onSessionLocked() {
  if (m_regionPick) {
    m_overlay.reset();
    std::exchange(m_regionPick, {})(std::nullopt);
  }
  m_preview.onSessionLocked();
  if (m_text != nullptr) {
    m_text->stop();
  }
  m_capture.screenLocked();
}

void ScreenshotService::shutdown() {
  m_preview.shutdown();
  m_capture.shutdown();
  m_text.reset();
}

void ScreenshotService::setTextReader(picture_text::Client& reader, std::function<void(PictureTextRead)> copied) {
  m_text = std::make_unique<capture::ScreenText>(
      reader,
      capture::ScreenText::Hooks{
          .pixels = [this](const std::string& output, auto done) { readHeld(output, std::move(done)); },
          .changed =
              [this] {
                if (m_overlay != nullptr) {
                  m_overlay->textChanged();
                }
              },
          .letGo =
              [this] {
                if (m_overlaySession) {
                  m_capture.cancelled(*m_overlaySession);
                }
              },
          .copied = std::move(copied),
          .keepBreaks = [this] { return m_configService.config().shell.pictureText.keepLineBreaks; },
      }
  );
}

void ScreenshotService::readHeld(
    const std::string& output, std::function<void(std::optional<ScreencopyImage>)> done
) {
  if (m_overlayStill == nullptr) {
    done(std::nullopt);
    return;
  }
  m_overlayStill->read(
      capture_session::ScreenTarget{output}, false, false,
      [output, done = std::move(done)](capture::HeldStill::Pictures pictures) {
        if (!pictures || pictures->empty()) {
          kLog.warn("no pixels of {} to read text from: {}", output, pictures ? std::string{} : pictures.error());
          done(std::nullopt);
          return;
        }
        done(std::move(pictures->front().image.image));
      }
  );
}

bool ScreenshotService::onPointerEvent(const PointerEvent& event) {
  if (m_countdown != nullptr && m_countdown->onPointerEvent(event)) {
    return true;
  }
  if (m_overlay != nullptr && m_overlay->onPointerEvent(event)) {
    return true;
  }
  if (m_page != nullptr && m_page->view() != nullptr && m_page->view()->onPointerEvent(event)) {
    return true;
  }
  return m_preview.onPointerEvent(event);
}

bool ScreenshotService::ownsSurface(const wl_surface* surface) const noexcept {
  return (m_overlay != nullptr && m_overlay->ownsSurface(surface))
      || (m_countdown != nullptr && m_countdown->ownsSurface(surface))
      || (m_page != nullptr && m_page->view() != nullptr && m_page->view()->ownsSurface(surface))
      || m_preview.ownsSurface(surface);
}

bool ScreenshotService::onKeyboardEvent(const KeyboardEvent& event) {
  if (!event.pressed) {
    return false;
  }
  if (m_overlay != nullptr && m_overlay->shown()) {
    return m_overlay->onKeyboardEvent(event);
  }
  if (m_countdown != nullptr) {
    return m_countdown->onKeyboardEvent(event);
  }
  if (m_page != nullptr && m_page->view() != nullptr && m_page->view()->onKeyboardEvent(event)) {
    return true;
  }
  if (m_preview.onKeyboardEvent(event)) {
    return true;
  }
  // Before the overlay is up, Escape still ends the screenshot.
  if (!unpickedSession() || !KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)) {
    return false;
  }
  cancelCapture();
  return true;
}

bool ScreenshotService::overlayBusy() const noexcept { return m_overlay != nullptr || unpickedSession().has_value(); }

ScreenshotService::OutputOptions ScreenshotService::outputOptionsFromConfig(const Config& config) {
  const auto& screenshot = config.shell.screenshot;
  OutputOptions options;
  options.saveToFile = screenshot.saveToFile;
  options.copyToClipboard = screenshot.copyToClipboard;
  options.pipeToCommand = screenshot.pipeToCommand;
  options.rememberLastRegion = screenshot.rememberLastRegion;
  options.showCursor = screenshot.showCursor;
  options.annotate = screenshot.annotate;
  options.showPreview = screenshot.showPreview;
  options.appendModeSuffix = screenshot.appendModeSuffix;
  options.pipeCommand = screenshot.pipeCommand;
  options.directory = screenshot.directory;
  options.filenamePattern = screenshot.filenamePattern;
  options.format = screenshot.format;
  return options;
}

void ScreenshotService::registerIpc(IpcService& ipc, const ConfigService& configService) {
  ipc.bind(noctalia::cli::msg::screenshotRegion, [this, &ipc, &configService](const std::string& args) -> std::string {
    auto request = parseScreenshotIpcRequest(
        noctalia::cli::msg::screenshotRegion, args, outputOptionsFromConfig(configService.config()), callerCwdOf(ipc)
    );
    if (!request) {
      return request.error();
    }
    if (!available()) {
      return "error: screen capture is not available on this compositor\n";
    }
    auto* renderContext = PanelManager::instance().renderContext();
    if (renderContext == nullptr) {
      return "error: render context unavailable\n";
    }
    beginRegionCapture(*renderContext, request->options);
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::screenshot, [this, &ipc, &configService](const std::string& args) -> std::string {
    auto request = parseScreenshotIpcRequest(
        noctalia::cli::msg::screenshot, args, outputOptionsFromConfig(configService.config()), callerCwdOf(ipc)
    );
    if (!request) {
      return request.error();
    }
    if (!available()) {
      return "error: screen capture is not available on this compositor\n";
    }
    auto* renderContext = PanelManager::instance().renderContext();
    if (renderContext == nullptr) {
      return "error: render context unavailable\n";
    }
    beginBarCapture(*renderContext, request->options);
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::copyText, [this](const std::string& args) -> std::string {
    if (!StringUtils::isBlank(args)) {
      return "error: copy-text takes no arguments\n";
    }
    if (m_locked && m_locked()) {
      return "error: the session is locked\n";
    }
    if (!available()) {
      return "error: screen capture is not available on this compositor\n";
    }
    if (m_text == nullptr) {
      return "error: text cannot be read without a session bus\n";
    }
    auto* renderContext = PanelManager::instance().renderContext();
    if (renderContext == nullptr) {
      return "error: render context unavailable\n";
    }
    beginTextCapture(*renderContext);
    return "ok\n";
  });

  ipc.bind(
      noctalia::cli::msg::screenshotFullscreen, [this, &ipc, &configService](const std::string& args) -> std::string {
        auto request = parseScreenshotIpcRequest(
            noctalia::cli::msg::screenshotFullscreen, args, outputOptionsFromConfig(configService.config()),
            callerCwdOf(ipc)
        );
        if (!request) {
          return request.error();
        }
        if (!available()) {
          return "error: screen capture is not available on this compositor\n";
        }
        const std::string& token = request->target;
        const auto& options = request->options;
        if (token == "all" || token == "*") {
          if (overlayBusy()) {
            return "error: a screenshot overlay is already active\n";
          }
          captureAllOutputs(options);
          return "ok\n";
        }
        if (token == "pick") {
          const auto outputs = validOutputs(m_wayland);
          if (outputs.size() <= 1) {
            captureFullscreen(options, outputs.empty() ? nullptr : outputs.front());
            return "ok\n";
          }
          auto* renderContext = PanelManager::instance().renderContext();
          if (renderContext == nullptr) {
            return "error: render context unavailable\n";
          }
          beginFullscreenCapture(*renderContext, options);
          return "ok\n";
        }
        if (!token.empty() && token != "pick") {
          auto output = resolveOutputSelector(m_wayland, token);
          if (!output) {
            return output.error();
          }
          captureFullscreen(options, *output);
          return "ok\n";
        }

        captureFullscreen(options);
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::screenshotAnnotate, [this, &ipc, &configService](const std::string& args) -> std::string {
        auto request = parseScreenshotIpcRequest(
            noctalia::cli::msg::screenshotAnnotate, args, outputOptionsFromConfig(configService.config()),
            callerCwdOf(ipc)
        );
        if (!request) {
          return request.error();
        }
        if (const auto started = markUpScreen(std::move(request->options)); !started) {
          return "error: " + started.error() + "\n";
        }
        return "ok\n";
      }
  );

  ipc.bind(noctalia::cli::msg::screenshotWindow, [this, &ipc, &configService](const std::string& args) -> std::string {
    auto request = parseScreenshotIpcRequest(
        noctalia::cli::msg::screenshotWindow, args, outputOptionsFromConfig(configService.config()), callerCwdOf(ipc)
    );
    if (!request) {
      return request.error();
    }
    if (!available()) {
      return "error: window capture is not available on this compositor\n";
    }
    if (overlayBusy()) {
      return "error: a screenshot overlay is already active\n";
    }
    const auto& options = request->options;
    if (!options.annotate && !hasAnyOutput(options)) {
      return "error: no screenshot output enabled\n";
    }
    auto target = resolveFocusedCaptureTarget();
    if (!target.has_value()) {
      return "error: " + target.error() + "\n";
    }
    captureWindow(std::move(*target), options);
    return "ok\n";
  });

  // With a path it opens that picture, without one the screen as it is now.
  ipc.bind(noctalia::cli::msg::annotate, [this, &ipc, &configService](const std::string& args) -> std::string {
    auto request = parseScreenshotIpcRequest(
        noctalia::cli::msg::annotate, args, outputOptionsFromConfig(configService.config()), callerCwdOf(ipc)
    );
    if (!request) {
      return request.error();
    }
    const std::string& path = request->target;
    if (path.empty()) {
      const auto started = markUpScreen(std::move(request->options));
      return started ? "ok\n" : "error: " + started.error() + "\n";
    }
    const std::string resolved = FileUtils::resolvePath(path, callerCwdOf(ipc)).string();
    if (const auto started = markUpFile(resolved, request->options); !started) {
      return "error: " + started.error() + " (" + resolved + ")\n";
    }
    return "ok\n";
  });
}

std::expected<std::string, std::string> ScreenshotService::resolveFocusedCaptureTarget() const {
  const auto identified = [this](ext_foreign_toplevel_handle_v1* handle) -> std::expected<std::string, std::string> {
    std::string identifier = m_wayland.identifierForExtHandle(handle);
    if (identifier.empty()) {
      return std::unexpected("focused window identity is not available yet");
    }
    return identifier;
  };

  auto focusedId = m_platform.focusedCompositorWindowId();
  if (!focusedId.has_value() || focusedId->empty()) {
    focusedId = m_platform.focusedExtToplevelIdentifier();
  }
  if (focusedId.has_value() && !focusedId->empty()) {
    if (auto* handle = m_platform.extHandleForCompositorWindowId(*focusedId); handle != nullptr) {
      return identified(handle);
    }
    if (m_platform.hasExactExtToplevelIdentity()) {
      return std::unexpected("focused window identity is not available yet: " + *focusedId);
    }
  } else if (m_platform.hasExactExtToplevelIdentity()) {
    return std::unexpected("no focused window identity reported by the compositor");
  }

  const auto focused = m_wayland.activeToplevel();
  if (!focused.has_value() || focused->handle == nullptr) {
    return std::unexpected("no focused window reported by the compositor");
  }
  const std::string appIdLower = StringUtils::toLower(focused->appId);
  const auto appBucketed =
      appIdLower.empty() ? m_wayland.extWindowsWithoutAppId() : m_wayland.extWindowsForApp(appIdLower, appIdLower);
  const auto siblings = appIdLower.empty() ? m_wayland.windowsWithoutAppId(nullptr)
                                           : m_wayland.windowsForApp(appIdLower, appIdLower, nullptr);
  std::size_t wlrSameTitleCount = 0;
  for (const auto& sibling : siblings) {
    if (!focused->title.empty() && sibling.title != focused->title) {
      continue;
    }
    ++wlrSameTitleCount;
  }
  const auto match = uniqueExtHandleForTitle(appBucketed, focused->title);
  if (match.matchCount == 0) {
    return std::unexpected("no window matches the focused window: " + focused->title);
  }
  if (match.handle == nullptr || wlrSameTitleCount != match.matchCount) {
    return std::unexpected("multiple windows match the focused window: " + focused->title);
  }
  return identified(match.handle);
}

wl_output* ScreenshotService::preferredCaptureOutput() const {
  if (wl_output* output = m_platform.preferredInteractiveOutput(); output != nullptr) {
    return output;
  }
  const auto outputs = validOutputs(m_wayland);
  return outputs.empty() ? nullptr : outputs.front();
}

void ScreenshotService::print(
    capture_session::PrintKind kind, const OutputOptions& options, std::function<void(bool delivered)> done
) {
  if (m_locked && m_locked()) {
    if (done) {
      done(false);
    }
    return;
  }
  capture::CaptureJob job = makeJob(options, std::move(done));
  // The bar can change what goes into the picture after the screens are held.
  const auto* pick = std::get_if<capture_session::PickMode>(&kind);
  job.adjustable = pick != nullptr && *pick == capture_session::PickMode::Bar;
  m_capture.print(std::move(kind), std::move(job));
}

void ScreenshotService::deliver(
    ScreencopyImage image, const OutputOptions& options, std::optional<std::filesystem::path> destPath,
    std::function<void(bool delivered)> done
) {
  if (!hasAnyOutput(options)) {
    notifyError("No screenshot output enabled");
    if (done) {
      done(false);
    }
    return;
  }
  capture::CaptureJob job = makeJob(options, std::move(done));
  job.outputs.editor = false;
  job.path = std::move(destPath);
  m_capture.deliver(std::move(image), std::move(job));
}

void ScreenshotService::captureWindow(std::string identifier, const OutputOptions& options) {
  print(capture_session::Target{capture_session::WindowTarget{std::move(identifier)}}, options);
}

void ScreenshotService::captureFullscreen(const OutputOptions& options, wl_output* output) {
  if (!available()) {
    notifyError("Screen capture is not available on this compositor");
    return;
  }
  if (!hasAnyOutput(options)) {
    notifyError("No screenshot output enabled");
    return;
  }
  if (output == nullptr) {
    output = preferredCaptureOutput();
  }
  const WaylandOutput* entry = output == nullptr ? nullptr : findOutput(m_wayland, output);
  if (entry == nullptr) {
    notifyError("No outputs available");
    return;
  }
  print(capture_session::Target{capture_session::ScreenTarget{entry->connectorName}}, options);
}

void ScreenshotService::captureFullscreenInteractive(RenderContext& renderContext, const OutputOptions& options) {
  if (!available()) {
    notifyError("Screen capture is not available on this compositor");
    return;
  }
  if (!hasAnyOutput(options)) {
    notifyError("No screenshot output enabled");
    return;
  }
  if (validOutputs(m_wayland).size() <= 1) {
    captureFullscreen(options);
    return;
  }
  beginFullscreenCapture(renderContext, options);
}

void ScreenshotService::captureAllOutputs(const OutputOptions& options) {
  if (!hasAnyOutput(options) && !options.annotate) {
    notifyError("No screenshot output enabled");
    return;
  }
  print(capture_session::Target{capture_session::AllScreensTarget{}}, options);
}

void ScreenshotService::beginRegionCapture(RenderContext& renderContext, const OutputOptions& options) {
  if (!available()) {
    notifyError("Screen capture is not available on this compositor");
    return;
  }
  if (!options.annotate && !hasAnyOutput(options)) {
    notifyError("No screenshot output enabled");
    return;
  }
  dropRegionPick();
  m_renderContext = &renderContext;
  // Later: what asked for the screenshot closes first.
  DeferredCall::callLaterIfAlive(m_alive, [this, options] { print(capture_session::PickMode::Area, options); });
}

void ScreenshotService::beginBarCapture(RenderContext& renderContext, const OutputOptions& options) {
  if (!available()) {
    notifyError("Screen capture is not available on this compositor");
    return;
  }
  if (!options.annotate && !hasAnyOutput(options)) {
    notifyError("No screenshot output enabled");
    return;
  }
  dropRegionPick();
  m_renderContext = &renderContext;
  DeferredCall::callLaterIfAlive(m_alive, [this, options] { print(capture_session::PickMode::Bar, options); });
}

void ScreenshotService::beginTextCapture(RenderContext& renderContext) {
  if (m_overlaySession && m_overlay != nullptr) {
    m_overlay->choose(capture_selection::Mode::Text);
    return;
  }
  dropRegionPick();
  m_renderContext = &renderContext;
  OutputOptions options = outputOptionsFromConfig(m_configService.config());
  options.showCursor = false;
  DeferredCall::callLaterIfAlive(m_alive, [this, options] { print(capture_session::PickMode::Text, options); });
}

// A screenshot takes the selection screen from another feature that picks an area, which then hears nothing.
void ScreenshotService::dropRegionPick() {
  if (m_regionPick) {
    m_regionPick = {};
    m_overlay.reset();
  }
}

void ScreenshotService::beginFullscreenCapture(RenderContext& renderContext, const OutputOptions& options) {
  if (!available()) {
    notifyError("Screen capture is not available on this compositor");
    return;
  }
  if (!hasAnyOutput(options)) {
    notifyError("No screenshot output enabled");
    return;
  }
  dropRegionPick();
  m_renderContext = &renderContext;
  DeferredCall::callLaterIfAlive(m_alive, [this, options] { print(capture_session::PickMode::Screen, options); });
}

void ScreenshotService::pickRegion(
    RenderContext& renderContext, std::function<void(std::optional<LogicalRect>)> onPicked
) {
  if (const auto session = unpickedSession()) {
    m_capture.cancelled(*session);
  }
  m_overlay.reset();
  m_renderContext = &renderContext;
  m_regionPick = std::move(onPicked);
  // Without the overlay first: what asked may capture the screens at once.
  const auto answer = [this](std::optional<LogicalRect> region) {
    m_overlay.reset();
    if (m_regionPick) {
      std::exchange(m_regionPick, {})(region);
    }
  };
  openOverlay(
      {.takeOnDraw = true, .settings = {}},
      {
          .take =
              [answer](capture_session::Target target, capture::ConfirmAction, std::uint8_t) {
                const auto* area = std::get_if<capture_session::AreaTarget>(&target);
                answer(area != nullptr ? std::optional(area->rect) : std::nullopt);
              },
          .cancel = [answer](std::optional<LogicalRect>) { answer(std::nullopt); },
          .failure =
              [this, answer](const std::string& message) {
                notifyError(message);
                answer(std::nullopt);
              },
          .change = [](const capture::BarSettings&) {},
          .otherFolder = [] {},
      }
  );
  m_overlay->show({});
}

void ScreenshotService::openOverlay(
    capture::CaptureOverlay::Setup setup, capture::CaptureOverlay::Callbacks callbacks
) {
  setup.uiScale = m_configService.config().accessibility.uiScale;
  setup.bottomTaken = m_bottomTaken;
  m_overlay = std::make_unique<capture::CaptureOverlay>(
      m_wayland, *m_renderContext, std::move(setup), std::move(callbacks)
  );
}

capture::BarSettings ScreenshotService::barSettings(const OutputOptions& options) const {
  return {
      .timer = static_cast<std::uint8_t>(m_configService.config().shell.screenshot.timer),
      .pointer = options.showCursor,
      .copy = options.copyToClipboard,
      // With no other place for the picture, there is no choice to copy it.
      .copyFixed = options.copyToClipboard && !options.saveToFile && !options.pipeToCommand,
      .sameArea = options.rememberLastRegion,
      .directory = options.directory,
      .folders = saveFolders(options.directory),
  };
}

void ScreenshotService::prepare(capture_session::SessionId session, capture_session::PickMode mode) {
  const capture::CaptureJob* job = m_capture.job(session);
  if (job == nullptr || m_renderContext == nullptr) {
    return;
  }
  const OutputOptions& options = job->settings->options;
  const bool bar = mode == capture_session::PickMode::Bar;
  const auto selects = [mode] {
    switch (mode) {
    case capture_session::PickMode::Bar:
    case capture_session::PickMode::Area:
      return capture_selection::Mode::Area;
    case capture_session::PickMode::Screen:
      return capture_selection::Mode::Screen;
    case capture_session::PickMode::Text:
      return capture_selection::Mode::Text;
    }
    return capture_selection::Mode::Area;
  }();
  m_regionPick = {};
  m_overlaySession = session;
  m_overlayStill = nullptr;
  openOverlay(
      {
          .mode = selects,
          .bar = bar,
          .takeOnDraw = mode == capture_session::PickMode::Area && !options.confirmRegion,
          .lastArea = selects == capture_selection::Mode::Area ? loadRememberedRegion() : std::nullopt,
          .settings = barSettings(options),
          .text = m_text.get(),
      },
      {
          .take =
              [this, session](capture_session::Target target, capture::ConfirmAction action, std::uint8_t delay) {
                picked(session, target, action, delay);
              },
          .cancel =
              [this, session](std::optional<LogicalRect> abandoned) {
                if (abandoned) {
                  rememberRegion(*abandoned);
                }
                m_capture.cancelled(session);
              },
          .failure =
              [this, session](const std::string& message) {
                notifyError(message);
                m_capture.cancelled(session);
              },
          .change = [this, session](const capture::BarSettings& next) { changed(session, next); },
          .otherFolder =
              [this, session] {
                m_capture.cancelled(session);
                PanelManager::instance().openSettingsWindow("entry:shell.screenshot.directory", true);
              },
          .copyText =
              [this](const capture::TextTarget& target) {
                if (m_text != nullptr) {
                  m_text->copy(target);
                }
              },
          .textMode =
              [this](std::vector<capture_selection::Screen> screens) {
                if (m_text == nullptr) {
                  return;
                }
                if (screens.empty()) {
                  m_text->stop();
                } else {
                  m_text->start(std::move(screens));
                }
              },
      }
  );
}

void ScreenshotService::show(capture_session::SessionId session, capture::HeldStill& still) {
  if (m_overlaySession != session || m_overlay == nullptr) {
    kLog.warn("no overlay can pick what was asked for");
    m_capture.cancelled(session);
    return;
  }
  m_overlayStill = &still;
  for (wl_surface* surface : m_overlay->surfaces()) {
    still.addOverlay(surface);
  }
  m_overlay->show(still.view());
}

void ScreenshotService::close(capture_session::SessionId session) {
  if (m_overlaySession != session) {
    return;
  }
  m_overlaySession.reset();
  m_overlayStill = nullptr;
  m_overlay.reset();
  if (m_text != nullptr) {
    m_text->stillGone();
  }
}

// The overlay has the keyboard while it is up: Print again only brings the focus to the bar.
void ScreenshotService::focus(capture_session::SessionId session) {
  if (m_overlaySession == session && m_overlay != nullptr) {
    m_overlay->focusBar();
  }
}

void ScreenshotService::countDown(capture_session::SessionId session, std::uint8_t seconds) {
  wl_output* output = m_wayland.lastPointerOutput();
  if (output == nullptr) {
    output = preferredCaptureOutput();
  }
  if (m_renderContext == nullptr || output == nullptr) {
    m_capture.cancelled(session);
    return;
  }
  m_countdown = std::make_unique<capture::CaptureCountdown>(
      m_wayland, *m_renderContext, output, seconds, m_configService.config().accessibility.uiScale, m_bottomTaken,
      capture::CaptureCountdown::Callbacks{
          .done =
              [this, session] {
                m_countdown.reset();
                m_capture.countedDown(session);
              },
          .cancel = [this, session] { m_capture.cancelled(session); },
      }
  );
}

void ScreenshotService::stopCountdown(capture_session::SessionId /*session*/) { m_countdown.reset(); }

std::unique_ptr<capture::GrowingPage>
ScreenshotService::grow(const capture_session::PageTarget& target, std::function<void(capture::PageResult)> done) {
  return std::make_unique<capture::PageCapture>(
      m_wayland, target,
      capture::PageCapture::Surfaces{
          .renderContext = m_renderContext,
          .uiScale = m_configService.config().accessibility.uiScale,
          .bottomTaken = m_bottomTaken,
      },
      [this](bool scrolling) {
        m_pageScrolling = scrolling;
        if (m_pageScrollingChanged) {
          m_pageScrollingChanged();
        }
      },
      m_page, std::move(done)
  );
}

void ScreenshotService::picked(
    capture_session::SessionId session, const capture_session::Target& target, capture::ConfirmAction action,
    std::uint8_t delay
) {
  const capture::CaptureJob* job = m_capture.job(session);
  if (job == nullptr) {
    return;
  }
  const OutputOptions& options = job->settings->options;
  if (const auto* area = std::get_if<capture_session::AreaTarget>(&target)) {
    rememberRegion(area->rect);
  }
  capture_session::Outputs outputs = job->outputs;
  // Options may have turned "Copy at once" after the job was made.
  outputs.clipboard = options.copyToClipboard;
  if (action != capture::ConfirmAction::None && options.skipAnnotateOnCopySave) {
    outputs.editor = false;
  }
  if (action == capture::ConfirmAction::ForceClipboard) {
    outputs.clipboard = true;
    outputs.file = false;
  } else if (action == capture::ConfirmAction::ForceSave) {
    outputs.clipboard = false;
    outputs.file = true;
  }
  m_capture.selected(session, target, outputs, delay);
}

void ScreenshotService::changed(capture_session::SessionId session, const capture::BarSettings& next) {
  const capture::CaptureJob* job = m_capture.job(session);
  if (job == nullptr) {
    return;
  }
  OutputOptions options = job->settings->options;
  const capture::BarSettings before = barSettings(options);
  const auto keep = [this](const char* key, auto value) {
    if (!m_configService.setOverride({"shell", "screenshot", key}, std::move(value))) {
      kLog.warn("could not keep the screenshot setting {}", key);
    }
  };
  if (next.timer != before.timer) {
    keep("timer", std::string(enumToKey(kScreenshotTimers, static_cast<ScreenshotTimer>(next.timer))));
  }
  if (next.pointer != before.pointer) {
    options.showCursor = next.pointer;
    keep("show_cursor", next.pointer);
  }
  if (next.copy != before.copy) {
    options.copyToClipboard = next.copy;
    keep("copy_to_clipboard", next.copy);
  }
  if (next.sameArea != before.sameArea) {
    options.rememberLastRegion = next.sameArea;
    keep("remember_last_region", next.sameArea);
  }
  if (next.directory != before.directory) {
    options.directory = next.directory;
    keep("directory", next.directory);
  }
  m_capture.adjust(session, options.showCursor, std::make_shared<const capture::CaptureSettings>(std::move(options)));
}

void ScreenshotService::cancelCapture() {
  if (const auto session = unpickedSession()) {
    m_capture.cancelled(*session);
  }
}

std::expected<void, std::string> ScreenshotService::offer(capture_session::SessionId session) {
  if (m_clipboard == nullptr || !m_clipboard->isAvailable()) {
    return std::unexpected("Clipboard is not available");
  }
  const auto offered = m_clipboard->offerImagePng();
  if (!offered) {
    return std::unexpected("Failed to copy screenshot to clipboard");
  }
  m_imageOffers[session] = *offered;
  return {};
}

void ScreenshotService::fill(capture_session::SessionId session, std::shared_ptr<const std::vector<std::uint8_t>> png) {
  if (const auto it = m_imageOffers.find(session); it != m_imageOffers.end()) {
    m_clipboard->fillImageOffer(it->second, std::move(png));
    m_imageOffers.erase(it);
  }
}

void ScreenshotService::end(capture_session::SessionId session) {
  if (const auto it = m_imageOffers.find(session); it != m_imageOffers.end()) {
    m_clipboard->endImageOffer(it->second);
    m_imageOffers.erase(it);
  }
}

void ScreenshotService::encode(
    std::shared_ptr<const ScreencopyImage> image, const capture::CaptureJob& job,
    std::function<void(capture::EncodedPicture)> done
) {
  const OutputOptions options = optionsOf(job);
  const std::optional<std::filesystem::path> path = job.path;
  const bool saveFile = options.saveToFile && path.has_value();
  // Clipboard and pipe consumers always receive PNG; only the saved file uses the configured format.
  const bool handedOn = options.copyToClipboard || pipes(options);
  BlockingPool::instance().run<capture::EncodedPicture>(
      m_alive,
      [image = std::move(image), format = options.format, quality = options.quality, saveFile, handedOn,
       path]() mutable {
        capture::EncodedPicture result;
        const auto failed = [&result](const std::string& error) {
          kLog.warn("screenshot encode failed: {}", error);
          result.error = error.empty() ? "Failed to encode screenshot" : error;
          return result;
        };
        std::string error;
        std::vector<std::uint8_t> png;
        if (handedOn || (saveFile && format == ScreenshotFormat::Png)) {
          png = encodePng(image->rgba.data(), image->width, image->height, &error);
          if (png.empty()) {
            return failed(error);
          }
        }
        if (path.has_value()) {
          std::error_code ec;
          std::filesystem::create_directories(path->parent_path(), ec);
          if (ec) {
            kLog.warn("screenshot directory create failed: {}", path->parent_path().string());
          }
        }
        if (saveFile) {
          if (format == ScreenshotFormat::Png) {
            result.file.assign(png.begin(), png.end());
          } else {
            const std::vector<std::uint8_t> encoded = encodeScreenshotFile(*image, format, quality, &error);
            if (encoded.empty()) {
              return failed(error);
            }
            result.file.assign(encoded.begin(), encoded.end());
          }
        }
        if (handedOn) {
          result.png = std::make_shared<const std::vector<std::uint8_t>>(std::move(png));
        }
        return result;
      },
      std::move(done)
  );
}

void ScreenshotService::write(const std::filesystem::path& path, std::string bytes, std::function<void(bool ok)> done) {
  andromeda::writeFileAsync(path, std::move(bytes), {}, std::move(done));
}

std::optional<std::filesystem::path>
ScreenshotService::filePath(const capture::CaptureJob& job, const capture_session::Target& target) {
  const OutputOptions options = optionsOf(job);
  if (!needsScreenshotPath(options) || std::holds_alternative<capture_session::EachScreenTarget>(target)) {
    return std::nullopt;
  }
  std::string label = "screenshot";
  if (std::holds_alternative<capture_session::AreaTarget>(target)) {
    label = "region";
  } else if (std::holds_alternative<capture_session::PageTarget>(target)) {
    label = "page";
  } else if (std::holds_alternative<capture_session::WindowTarget>(target)) {
    label = "window";
  } else if (std::holds_alternative<capture_session::AllScreensTarget>(target)) {
    // With one screen the picture of all of them is that screen's.
    const auto outputs = validOutputs(m_wayland);
    const WaylandOutput* only = outputs.size() == 1 ? findOutput(m_wayland, outputs.front()) : nullptr;
    label = only == nullptr ? "desktop" : only->connectorName.empty() ? "monitor-1" : only->connectorName;
  }
  return makeScreenshotPath(options, label);
}

void ScreenshotService::shutter(const capture_session::Target& /*target*/) { playCaptureSound(); }

void ScreenshotService::pipe(const capture::CaptureJob& job, std::shared_ptr<const std::vector<std::uint8_t>> png) {
  const OutputOptions& options = job.settings->options;
  if (pipes(options)) {
    pipePngToCommandAsync(options.pipeCommand, *png, job.path);
  }
}

void ScreenshotService::saved(
    capture_session::SessionId session, const capture::CaptureJob& job, const std::filesystem::path& path
) {
  if (!optionsOf(job).showPreview) {
    notifySaved(path);
    return;
  }
  m_preview.saved(session, path);
}

void ScreenshotService::stillAhead() { m_preview.hideForStill(); }

void ScreenshotService::stillOver() { m_preview.showAfterStill(); }

void ScreenshotService::previewReady(
    capture_session::SessionId session, const capture::CaptureJob& job, std::shared_ptr<const ScreencopyImage> image,
    double scale, bool copyPending, const std::optional<std::string>& copyError
) {
  if (auto* renderContext = PanelManager::instance().renderContext(); renderContext != nullptr) {
    setRenderContext(renderContext);
  }
  const OutputOptions options = optionsOf(job);
  if (!options.showPreview || (m_locked && m_locked())) {
    return;
  }
  const bool filePending = options.saveToFile && job.path.has_value();
  std::string folderHint;
  if (job.path) {
    const auto parent = job.path->parent_path();
    folderHint = parent.has_filename() ? parent.filename().string() : parent.string();
  }
  m_preview.added(session, std::move(image), scale, copyPending, filePending, copyError, std::move(folderHint));
}

void ScreenshotService::previewEncoded(
    capture_session::SessionId session, bool copied, std::shared_ptr<const std::vector<std::uint8_t>> png
) {
  m_preview.encoded(session, copied, std::move(png));
}

void ScreenshotService::failed(
    capture_session::SessionId session, capture_session::Failure failure, const std::string& reason
) {
  // The preview drops what names no card of its own. A failed write has no cause to show beyond "Not saved".
  switch (failure) {
  case capture_session::Failure::NotSaved:
    m_preview.failed(session, capture_preview::FailLeg::File, {});
    break;
  case capture_session::Failure::NotCopied:
    m_preview.failed(session, capture_preview::FailLeg::Copy, reason);
    break;
  case capture_session::Failure::Encode:
    m_preview.failed(session, capture_preview::FailLeg::Copy, reason);
    m_preview.failed(session, capture_preview::FailLeg::File, reason);
    break;
  case capture_session::Failure::NotDelivered:
    m_preview.failed(session, capture_preview::FailLeg::Copy, reason);
    m_preview.failed(session, capture_preview::FailLeg::File, {});
    break;
  case capture_session::Failure::Capture:
  case capture_session::Failure::ScreenRemoved:
    break;
  }
  std::string message = reason;
  switch (failure) {
  case capture_session::Failure::ScreenRemoved:
    message = "A screen was removed";
    break;
  case capture_session::Failure::NotSaved:
    message = reason + ". The picture is on the clipboard.";
    break;
  case capture_session::Failure::Capture:
  case capture_session::Failure::Encode:
  case capture_session::Failure::NotCopied:
  case capture_session::Failure::NotDelivered:
    break;
  }
  kLog.warn("screenshot failed: {}", message);
  notifyError(message.empty() ? "Screenshot failed" : message);
}

// The mark-up window has the picture until its user is done; what comes back is delivered as a job of its own.
void ScreenshotService::edit(std::vector<capture::Picture> pictures, capture::CaptureJob job) {
  OutputOptions options = optionsOf(job);
  options.annotate = true;
  if (!hasAnyOutput(options)) {
    options.copyToClipboard = true; // Done has to do something with the picture.
  }
  markUp(std::move(pictures.front().image.image), {}, options, std::move(job.path), std::move(job.done));
}

void ScreenshotService::markUp(
    ScreencopyImage image, std::string title, const OutputOptions& options,
    std::optional<std::filesystem::path> destPath, std::function<void(bool delivered)> done
) {
  if (m_markup == nullptr) {
    unmarked(std::move(image), options, std::move(destPath), done);
    return;
  }
  m_markup->edit(
      {.image = std::move(image), .title = title, .folder = outputDirectory(options), .onDisk = !options.annotate},
      [this, title, options, destPath = std::move(destPath),
       done = std::move(done)](std::expected<capture::MarkupClient::Edited, capture::MarkupClient::Failed> edited) {
        if (!edited && edited.error().opened) {
          marksLost(std::move(edited.error().image), title, options, destPath);
          if (done) {
            done(false);
          }
          return;
        }
        if (!edited) {
          unmarked(std::move(edited.error().image), options, destPath, done);
          return;
        }
        switch (edited->how) {
        case markup_wire::How::Cancelled:
          if (done) {
            done(false);
          }
          return;
        case markup_wire::How::Copy: {
          OutputOptions copy = options;
          copy.copyToClipboard = true;
          copy.saveToFile = false;
          copy.pipeToCommand = false;
          deliver(std::move(edited->image), copy, std::nullopt, done);
          return;
        }
        case markup_wire::How::Done:
          deliver(std::move(edited->image), options, destPath, done);
          return;
        }
      }
  );
}

void ScreenshotService::unmarked(
    ScreencopyImage image, const OutputOptions& options, std::optional<std::filesystem::path> destPath,
    std::function<void(bool delivered)> done
) {
  // A picture from disk is still there; a screenshot is delivered as it was taken.
  const bool lost = options.annotate;
  m_notifications.addInternal(
      kShellNotificationAppName, i18n::tr("bar.screenshot.markup-failed"),
      lost ? i18n::tr("bar.screenshot.markup-failed-body") : std::string{}, Urgency::Critical
  );
  if (lost) {
    deliver(std::move(image), options, std::move(destPath), std::move(done));
  } else if (done) {
    done(false);
  }
}

// The window was open and is gone. The picture as it was taken may show what was hidden in it, so it goes nowhere by
// itself; the window can have it again.
void ScreenshotService::marksLost(
    ScreencopyImage image, std::string title, const OutputOptions& options,
    std::optional<std::filesystem::path> destPath
) {
  const uint32_t id = m_notifications.addOrReplace(
      NotificationRequest{
          .appName = kShellNotificationAppName,
          .summary = i18n::tr("bar.screenshot.markup-stopped"),
          .body = i18n::tr("bar.screenshot.markup-stopped-body"),
          .urgency = Urgency::Critical,
          .timeout = 0,
          .origin = NotificationOrigin::Internal,
          .persistInHistory = true,
          .actions = {"reopen", i18n::tr("bar.screenshot.markup-reopen")},
      }
  );
  auto held = std::make_shared<ScreencopyImage>(std::move(image));
  m_unfinished.insert_or_assign(id, [this, held, title = std::move(title), options, destPath = std::move(destPath)] {
    markUp(std::move(*held), title, options, destPath);
  });
}

std::expected<void, std::string> ScreenshotService::markUpScreen(OutputOptions options) {
  if (!available()) {
    return std::unexpected("screen capture is not available on this compositor");
  }
  if (overlayBusy()) {
    return std::unexpected("a screenshot overlay is already active");
  }
  wl_output* output = preferredCaptureOutput();
  const WaylandOutput* screen = output == nullptr ? nullptr : findOutput(m_wayland, output);
  if (screen == nullptr) {
    return std::unexpected("no outputs available");
  }
  options.annotate = true;
  print(capture_session::Target{capture_session::ScreenTarget{screen->connectorName}}, options);
  return {};
}

std::expected<void, std::string> ScreenshotService::markUpFile(const std::string& path, OutputOptions options) {
  auto image = loadImageForMarkUp(path);
  if (!image) {
    return std::unexpected(image.error());
  }
  options.annotate = false;
  if (!hasAnyOutput(options)) {
    options.copyToClipboard = true;
  }
  // Done writes a new screenshot file rather than overwriting the source image.
  std::optional<std::filesystem::path> destPath =
      needsScreenshotPath(options) ? std::optional(makeScreenshotPath(options, "annotated")) : std::nullopt;
  markUp(std::move(*image), std::filesystem::path(path).stem().string(), options, std::move(destPath));
  return {};
}

std::filesystem::path ScreenshotService::outputDirectory(const OutputOptions& options) const {
  if (options.directory.empty()) {
    return FileUtils::defaultPicturesDirectory();
  }
  return FileUtils::expandUserPath(options.directory);
}

std::filesystem::path
ScreenshotService::makeScreenshotPath(const OutputOptions& options, const std::string& labelBase) const {
  const auto dir = outputDirectory(options);
  const std::string_view extension = screenshotExtension(options.format);
  // Without the mode suffix, two captures in the same second share a stem: number the later one.
  constexpr int kMaxCollisionSuffix = 10000;
  for (int attempt = 0; attempt < kMaxCollisionSuffix; ++attempt) {
    std::string filename = formatFilenameStem(options.filenamePattern, labelBase, attempt, options.appendModeSuffix);
    filename.append(extension);
    std::filesystem::path path = dir / filename;
    std::error_code ec;
    if (!m_capture.reserves(path) && !std::filesystem::exists(path, ec)) {
      return path;
    }
  }
  std::string filename =
      formatFilenameStem(options.filenamePattern, labelBase, kMaxCollisionSuffix, options.appendModeSuffix);
  filename.append(extension);
  return dir / filename;
}

void ScreenshotService::notifySaved(const std::filesystem::path& path) {
  const uint32_t id = m_notifications.addOrReplace(
      NotificationRequest{
          .appName = kShellNotificationAppName,
          .summary = "Screenshot saved",
          .body = path.string(),
          .origin = NotificationOrigin::Internal,
          .actions = {
              "open", i18n::tr("notifications.actions.open"), "reveal", i18n::tr("notifications.actions.show-in-folder")
          },
      }
  );
  m_savedNotifications.insert_or_assign(id, path);
}

void ScreenshotService::notifyError(const std::string& message) {
  m_notifications.addInternal(kShellNotificationAppName, "Screenshot failed", message, Urgency::Critical);
}

void ScreenshotService::copyFromPreview(capture::CapturePreviewUi::PictureSource source) {
  if (m_clipboard == nullptr || !m_clipboard->isAvailable()) {
    notifyError("Clipboard is not available");
    return;
  }
  // An offer takes the clipboard over: none is made with no picture left to fill it.
  if (!source.path && !source.full && (!source.png || source.png->empty())) {
    notifyError("Failed to copy screenshot to clipboard");
    return;
  }
  const auto offered = m_clipboard->offerImagePng();
  if (!offered) {
    notifyError("Failed to copy screenshot to clipboard");
    return;
  }
  if (source.png && !source.png->empty()) {
    m_clipboard->fillImageOffer(*offered, source.png);
    return;
  }
  const std::uint64_t offerId = *offered;
  BlockingPool::instance().run<std::shared_ptr<const std::vector<std::uint8_t>>>(
      m_alive,
      [source = std::move(source)]() -> std::shared_ptr<const std::vector<std::uint8_t>> {
        std::string error;
        if (source.path) {
          if (auto loaded = loadImageFile(source.path->string()); loaded && loaded->width > 0 && loaded->height > 0) {
            auto png = encodePng(loaded->rgba.data(), loaded->width, loaded->height, &error);
            if (!png.empty()) {
              return std::make_shared<const std::vector<std::uint8_t>>(std::move(png));
            }
          }
        }
        if (source.full && source.full->width > 0 && source.full->height > 0 && !source.full->rgba.empty()) {
          auto png = encodePng(source.full->rgba.data(), source.full->width, source.full->height, &error);
          if (!png.empty()) {
            return std::make_shared<const std::vector<std::uint8_t>>(std::move(png));
          }
        }
        return nullptr;
      },
      [this, offerId](std::shared_ptr<const std::vector<std::uint8_t>> png) {
        if (png && !png->empty()) {
          m_clipboard->fillImageOffer(offerId, std::move(png));
        } else {
          m_clipboard->endImageOffer(offerId);
          notifyError("Failed to copy screenshot to clipboard");
        }
      }
  );
}

void ScreenshotService::editFromPreview(capture::CapturePreviewUi::PictureSource source) {
  OutputOptions options = outputOptionsFromConfig(m_configService.config());
  if (source.path) {
    if (const auto started = markUpFile(source.path->string(), options); !started) {
      notifyError(started.error());
    }
    return;
  }
  if (source.full && source.full->width > 0 && source.full->height > 0 && !source.full->rgba.empty()) {
    options.annotate = true;
    markUp(*source.full, {}, options, std::nullopt);
    return;
  }
  if (!source.png || source.png->empty()) {
    return;
  }
  BlockingPool::instance().run<std::optional<ScreencopyImage>>(
      m_alive,
      [png = source.png]() -> std::optional<ScreencopyImage> {
        auto loaded = loadImageData(*png);
        if (!loaded || loaded->width <= 0 || loaded->height <= 0) {
          return std::nullopt;
        }
        return ScreencopyImage{.width = loaded->width, .height = loaded->height, .rgba = std::move(loaded->rgba)};
      },
      [this, options](std::optional<ScreencopyImage> image) mutable {
        if (!image) {
          notifyError("Failed to open screenshot for mark-up");
          return;
        }
        options.annotate = true;
        markUp(std::move(*image), {}, options, std::nullopt);
      }
  );
}

void ScreenshotService::setSoundPlayer(SoundPlayer* soundPlayer) { m_soundPlayer = soundPlayer; }

void ScreenshotService::playCaptureSound() {
  if (m_soundPlayer != nullptr) {
    m_soundPlayer->play(SoundPlayer::kEventScreenCapture);
  }
}

std::vector<std::string> screenshotPipeArgv(std::string_view command) {
  const std::string text(command);
  gchar** parsed = nullptr;
  if (!g_shell_parse_argv(text.c_str(), nullptr, &parsed, nullptr)) {
    return {};
  }
  std::vector<std::string> argv;
  for (gchar** arg = parsed; *arg != nullptr; ++arg) {
    argv.emplace_back(*arg);
  }
  g_strfreev(parsed);
  return argv;
}
