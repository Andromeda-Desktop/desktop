#include "capture/screenshot_service.h"

#include "cli/help.h"
#include "cli/parse.h"
#include "cli/schema.h"
#include "cli/schema_msg.h"
#include "compositors/compositor_platform.h"
#include "config/color_spec.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "hooks/legacy_env.h"
#include "config/schema/ranges.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/input/key_chord.h"
#include "core/input/key_modifiers.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/process/process.h"
#include "dbus/file_manager1.h"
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

#include <glib.h>
#include "clipboard/clipboard_service.h"
#include "compositors/shell_wayland_connection.h"
#include "wayland/wayland_seat.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <expected>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <nlohmann/json.hpp>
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
  constexpr const char* kAnnotateStateOwner = "annotate";
  constexpr const char* kBackdropStateKey = "backdrop";

  [[nodiscard]] std::optional<double> parseDouble(std::string_view text) {
    double value = 0.0;
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value)) {
      return std::nullopt;
    }
    return value;
  }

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

  [[nodiscard]] std::optional<capture::AnnotationColor> parseAnnotationColor(std::string_view text) {
    std::array<float, 4> channels{};
    std::size_t index = 0;
    std::size_t start = 0;
    while (index < channels.size()) {
      const std::size_t comma = text.find(',', start);
      const std::string_view field = text.substr(start, comma == std::string_view::npos ? comma : comma - start);
      const auto parsed = parseDouble(field);
      if (!parsed.has_value()) {
        return std::nullopt;
      }
      channels[index] = std::clamp(static_cast<float>(*parsed), 0.0F, 1.0F);
      ++index;
      if (comma == std::string_view::npos) {
        break;
      }
      start = comma + 1;
    }
    if (index != channels.size()) {
      return std::nullopt;
    }
    return capture::AnnotationColor{
        .r = channels[0],
        .g = channels[1],
        .b = channels[2],
        .a = channels[3],
    };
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

  // Decoded file pixels stand in for a capture: straight RGBA, no cursor variant.
  [[nodiscard]] std::expected<capture::ScreenshotImage, std::string> loadImageForAnnotation(const std::string& path) {
    auto loaded = loadImageFile(path);
    if (!loaded) {
      return std::unexpected(loaded.error());
    }
    if (loaded->width <= 0 || loaded->height <= 0) {
      return std::unexpected("image has no pixels");
    }
    return capture::ScreenshotImage{
        .image = ScreencopyImage{.width = loaded->width, .height = loaded->height, .rgba = std::move(loaded->rgba)},
        .cursorStatus = capture::CursorToggleStatus::NotCaptured,
    };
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
    const std::filesystem::path pictures = FileUtils::defaultPicturesDirectory();
    const auto label = [](const std::filesystem::path& path) {
      const std::string name = path.filename().string();
      return name.empty() ? path.parent_path().filename().string() : name;
    };
    std::vector<capture::FolderChoice> folders{{.label = label(pictures), .path = {}}};
    std::vector<std::filesystem::path> offered{pictures / "Screenshots"};
    for (const GUserDirectory kind : {G_USER_DIRECTORY_DESKTOP, G_USER_DIRECTORY_DOCUMENTS, G_USER_DIRECTORY_DOWNLOAD}) {
      if (const char* dir = g_get_user_special_dir(kind); dir != nullptr) {
        offered.emplace_back(dir);
      }
    }
    std::vector<std::filesystem::path> listed{pictures};
    if (!current.empty()) {
      const std::filesystem::path path = FileUtils::expandUserPath(current);
      const auto found = std::ranges::find(offered, path);
      if (found == offered.end()) {
        offered.insert(offered.begin(), path);
      } else {
        // Kept under the words that the setting has, so that it shows as the chosen one.
        folders.push_back({.label = label(path), .path = current});
        listed.push_back(path);
      }
    }
    for (const std::filesystem::path& path : offered) {
      std::error_code ec;
      const bool inUse = !current.empty() && path == FileUtils::expandUserPath(current);
      if (std::ranges::find(listed, path) != listed.end() || (!inUse && !std::filesystem::is_directory(path, ec))) {
        continue;
      }
      listed.push_back(path);
      folders.push_back({.label = label(path), .path = inUse ? current : path.string()});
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
      ScreenshotBoolFlag{"--close-on-copy", "--no-close-on-copy", &ScreenshotService::OutputOptions::closeOnCopy},
      ScreenshotBoolFlag{"--close-on-save", "--no-close-on-save", &ScreenshotService::OutputOptions::closeOnSave},
      ScreenshotBoolFlag{"--copy-on-close", "--no-copy-on-close", &ScreenshotService::OutputOptions::copyOnClose},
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
      m_stillPort(wayland, [] { return PanelManager::instance().renderContext(); }), m_capture(
                                                                                         capture::CapturePorts{
                                                                                             .still = m_stillPort,
                                                                                             .overlay = *this,
                                                                                             .clipboard = *this,
                                                                                             .encoder = *this,
                                                                                             .files = *this,
                                                                                             .shell = *this,
                                                                                         }
                                                                                     ) {
  m_notifications.addInternalActionCallback(
      [this](uint32_t id, const std::string& action, const std::string& token, const std::string& /*sender*/) {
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
  });
}

void ScreenshotService::setSessionBus(SessionBus* bus) { m_fileManager = std::make_unique<FileManager1>(bus); }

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

bool ScreenshotService::annotating() const noexcept {
  return m_annotationOverlay != nullptr && m_annotationOverlay->isActive();
}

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
  // The overlay can have new surfaces: the still draws over its picture only what it was told about.
  if (m_overlay != nullptr && m_overlay->onOutputChange() && m_overlayStill != nullptr) {
    for (wl_surface* surface : m_overlay->surfaces()) {
      m_overlayStill->addOverlay(surface);
    }
  }
  if (m_countdown != nullptr) {
    m_countdown->onOutputChange();
  }
  if (m_annotationOverlay != nullptr) {
    m_annotationOverlay->onOutputChange();
  }
}

void ScreenshotService::onSessionLocked() {
  if (m_regionPick) {
    m_overlay.reset();
    std::exchange(m_regionPick, {})(std::nullopt);
  }
  if (m_text != nullptr) {
    m_text->stop();
  }
  m_capture.screenLocked();
}

void ScreenshotService::shutdown() {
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
  if (annotating()) {
    return m_annotationOverlay->onPointerEvent(event);
  }
  if (m_countdown != nullptr) {
    return m_countdown->onPointerEvent(event);
  }
  return m_overlay != nullptr && m_overlay->onPointerEvent(event);
}

bool ScreenshotService::ownsSurface(const wl_surface* surface) const noexcept {
  return (annotating() && m_annotationOverlay->ownsSurface(surface))
      || (m_overlay != nullptr && m_overlay->ownsSurface(surface))
      || (m_countdown != nullptr && m_countdown->ownsSurface(surface));
}

bool ScreenshotService::onKeyboardEvent(const KeyboardEvent& event) {
  if (annotating() && m_annotationOverlay->onKeyboardEvent(event)) {
    return true;
  }

  if (!event.pressed) {
    return false;
  }
  if (m_overlay != nullptr) {
    return m_overlay->onKeyboardEvent(event);
  }
  if (m_countdown != nullptr) {
    return m_countdown->onKeyboardEvent(event);
  }
  // Before the overlay is up, Escape still ends the screenshot.
  if (!unpickedSession() || !KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)) {
    return false;
  }
  cancelCapture();
  return true;
}

bool ScreenshotService::overlayBusy() const noexcept {
  return m_overlay != nullptr || annotating() || unpickedSession().has_value();
}

ScreenshotService::OutputOptions ScreenshotService::outputOptionsFromConfig(const Config& config) {
  const auto& screenshot = config.shell.screenshot;
  OutputOptions options;
  options.saveToFile = screenshot.saveToFile;
  options.copyToClipboard = screenshot.copyToClipboard;
  options.pipeToCommand = screenshot.pipeToCommand;
  options.rememberLastRegion = screenshot.rememberLastRegion;
  options.showCursor = screenshot.showCursor;
  options.annotate = screenshot.annotate;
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
    if (annotating()) {
      return "error: a screenshot overlay is already active\n";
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
    if (annotating()) {
      return "error: a screenshot overlay is already active\n";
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
    if (annotating()) {
      return "error: a screenshot overlay is already active\n";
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
        if (annotating()) {
          return "error: a screenshot overlay is already active\n";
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
        if (!available()) {
          return "error: screen capture is not available on this compositor\n";
        }
        if (overlayBusy()) {
          return "error: a screenshot overlay is already active\n";
        }
        auto* renderContext = PanelManager::instance().renderContext();
        if (renderContext == nullptr) {
          return "error: render context unavailable\n";
        }
        beginAnnotation(*renderContext, request->options, true);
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

  // The live annotator draws over running apps, so it opens without screencopy;
  // only its Freeze action needs capture support. With a path it edits that image instead.
  ipc.bind(noctalia::cli::msg::annotate, [this, &ipc, &configService](const std::string& args) -> std::string {
    auto request = parseScreenshotIpcRequest(
        noctalia::cli::msg::annotate, args, outputOptionsFromConfig(configService.config()), callerCwdOf(ipc)
    );
    if (!request) {
      return request.error();
    }
    if (overlayBusy()) {
      return "error: a screenshot overlay is already active\n";
    }
    auto* renderContext = PanelManager::instance().renderContext();
    if (renderContext == nullptr) {
      return "error: render context unavailable\n";
    }
    const auto& options = request->options;
    const std::string& path = request->target;
    if (path.empty()) {
      beginAnnotation(*renderContext, options, false);
      return "ok\n";
    }
    const std::string resolved = FileUtils::resolvePath(path, callerCwdOf(ipc)).string();
    if (const auto started = beginImageFileAnnotation(*renderContext, resolved, options); !started) {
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
  if (annotating()) {
    notifyError("An annotation overlay is already active");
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
  if (annotating()) {
    notifyError("An annotation overlay is already active");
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
  if (annotating()) {
    notifyError("An annotation overlay is already active");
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
  if (annotating()) {
    notifyError("An annotation overlay is already active");
    return;
  }
  dropRegionPick();
  m_renderContext = &renderContext;
  DeferredCall::callLaterIfAlive(m_alive, [this, options] { print(capture_session::PickMode::Screen, options); });
}

void ScreenshotService::pickRegion(
    RenderContext& renderContext, std::function<void(std::optional<LogicalRect>)> onPicked
) {
  if (annotating()) {
    onPicked(std::nullopt);
    return;
  }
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
      {}, {.takeOnDraw = true, .settings = {}},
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
}

void ScreenshotService::openOverlay(
    capture::HeldView view, capture::CaptureOverlay::Setup setup, capture::CaptureOverlay::Callbacks callbacks
) {
  setup.uiScale = m_configService.config().accessibility.uiScale;
  m_overlay = std::make_unique<capture::CaptureOverlay>(
      m_wayland, *m_renderContext, std::move(view), std::move(setup), std::move(callbacks)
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

void ScreenshotService::show(
    capture_session::SessionId session, capture_session::PickMode mode, capture::HeldStill& still
) {
  const capture::CaptureJob* job = m_capture.job(session);
  if (job == nullptr || m_renderContext == nullptr) {
    kLog.warn("no overlay can pick what was asked for");
    m_capture.cancelled(session);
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
  m_overlayStill = &still;
  openOverlay(
      still.view(),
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
  for (wl_surface* surface : m_overlay->surfaces()) {
    still.addOverlay(surface);
  }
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
      m_wayland, *m_renderContext, output, seconds, m_configService.config().accessibility.uiScale,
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
    ScreencopyImage image, const capture::CaptureJob& job, std::function<void(capture::EncodedPicture)> done
) {
  const OutputOptions options = optionsOf(job);
  const std::optional<std::filesystem::path> path = job.path;
  const bool saveFile = options.saveToFile && path.has_value();
  // Clipboard and pipe consumers always receive PNG; only the saved file uses the configured format.
  const bool handedOn = options.copyToClipboard || pipes(options);
  BlockingPool::instance().run<capture::EncodedPicture>(
      m_alive,
      [image = std::move(image), backdrop = options.backdrop, format = options.format, quality = options.quality,
       saveFile, handedOn, path]() mutable {
        capture::EncodedPicture result;
        const auto failed = [&result](const std::string& error) {
          kLog.warn("screenshot encode failed: {}", error);
          result.error = error.empty() ? "Failed to encode screenshot" : error;
          return result;
        };
        if (backdrop.has_value()) {
          image = capture::applyScreenshotBackdrop(image, *backdrop);
        }
        std::string error;
        std::vector<std::uint8_t> png;
        if (handedOn || (saveFile && format == ScreenshotFormat::Png)) {
          png = encodePng(image.rgba.data(), image.width, image.height, &error);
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
            const std::vector<std::uint8_t> encoded = encodeScreenshotFile(image, format, quality, &error);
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

void ScreenshotService::shutter(const capture_session::Target& target) {
  // Holding the screens for the mark-up editor takes no picture yet.
  if (!std::holds_alternative<capture_session::EachScreenTarget>(target)) {
    playCaptureSound();
  }
}

void ScreenshotService::pipe(const capture::CaptureJob& job, std::shared_ptr<const std::vector<std::uint8_t>> png) {
  const OutputOptions& options = job.settings->options;
  if (pipes(options)) {
    pipePngToCommandAsync(options.pipeCommand, *png, job.path);
  }
}

void ScreenshotService::saved(const std::filesystem::path& path) { notifySaved(path); }

void ScreenshotService::failed(
    capture_session::SessionId /*session*/, capture_session::Failure failure, const std::string& reason
) {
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

void ScreenshotService::edit(std::vector<capture::Picture> pictures, capture::CaptureJob job) {
  if (pictures.front().output.empty()) {
    beginImageAnnotation(std::move(pictures.front().image), optionsOf(job), std::move(job.path));
    return;
  }

  // The frozen annotator: each screen's picture lies on its screen.
  std::vector<capture::FrozenScreenshot> frozen;
  for (capture::Picture& picture : pictures) {
    const auto output = std::ranges::find(m_wayland.outputs(), picture.output, &WaylandOutput::connectorName);
    if (output != m_wayland.outputs().end()) {
      frozen.push_back({.output = output->output, .image = std::move(picture.image)});
    }
  }
  ensureAnnotationOverlay();
  if (m_annotationOverlay == nullptr) {
    notifyError("Render context unavailable");
    return;
  }
  if (frozen.empty()) {
    notifyError("Failed to freeze the screen");
    if (m_annotationOverlay->isActive()) {
      m_annotationOverlay->resumeAfterCapture();
    }
    return;
  }
  m_annotationOverlay->setFrozenScreenshots(std::move(frozen));
  if (m_annotationOverlay->isActive()) {
    m_annotationOverlay->resumeAfterCapture();
  } else {
    ++m_annotationSession;
    m_annotationOverlay->begin();
  }
}

capture::AnnotationToolState ScreenshotService::loadAnnotationToolState() const {
  capture::AnnotationToolState state = capture::defaultAnnotationToolState();
  if (const auto tool = m_configService.stateString(kAnnotateStateOwner, "tool"); tool.has_value()) {
    if (const auto parsed = capture::annotationToolFromName(*tool); parsed.has_value()) {
      state.tool = *parsed;
    }
  }
  if (const auto fill = m_configService.stateString(kAnnotateStateOwner, "fill"); fill.has_value()) {
    if (const auto parsed = capture::annotationFillModeFromName(*fill); parsed.has_value()) {
      state.fill = *parsed;
    }
  }
  if (const auto encoded = m_configService.stateString(kAnnotateStateOwner, "toolbar_positions"); encoded.has_value()) {
    const nlohmann::json positions = nlohmann::json::parse(*encoded, nullptr, false);
    bool invalid = !positions.is_object();
    if (positions.is_object()) {
      for (const auto& [outputName, position] : positions.items()) {
        if (outputName.empty() || !position.is_object()) {
          invalid = true;
          continue;
        }
        const auto x = position.find("x");
        const auto y = position.find("y");
        if (x == position.end() || y == position.end() || !x->is_number() || !y->is_number()) {
          invalid = true;
          continue;
        }
        const double parsedX = x->get<double>();
        const double parsedY = y->get<double>();
        if (!std::isfinite(parsedX) || !std::isfinite(parsedY)) {
          invalid = true;
          continue;
        }
        state.toolbarPositions.insert_or_assign(outputName, capture::AnnotationPoint{.x = parsedX, .y = parsedY});
      }
    }
    if (invalid) {
      kLog.warn("invalid annotation toolbar position state");
    }
  }
  for (std::size_t i = 0; i < capture::kAnnotationToolCount; ++i) {
    const std::string name(capture::annotationToolName(static_cast<capture::AnnotationTool>(i)));
    if (const auto width = m_configService.stateString(kAnnotateStateOwner, std::format("width_{}", name));
        width.has_value()) {
      if (const auto parsed = parseDouble(*width); parsed.has_value()) {
        state.width[i] = *parsed;
      }
    }
    if (const auto color = m_configService.stateString(kAnnotateStateOwner, std::format("color_{}", name));
        color.has_value()) {
      if (const auto parsed = parseAnnotationColor(*color); parsed.has_value()) {
        state.color[i] = *parsed;
      }
    }
  }
  return state;
}

void ScreenshotService::persistAnnotationToolState(std::string_view key, std::string_view value) {
  (void)m_configService.setStateString(kAnnotateStateOwner, key, value);
}

void ScreenshotService::ensureAnnotationOverlay() {
  if (m_renderContext == nullptr) {
    m_renderContext = PanelManager::instance().renderContext();
  }
  if (m_renderContext == nullptr) {
    return;
  }
  if (m_annotationOverlay == nullptr) {
    m_annotationOverlay = std::make_unique<capture::AnnotationOverlay>();
  }
  m_annotationOverlay->initialize(m_wayland, m_renderContext);
  m_annotationOverlay->setStateSetter([this](std::string_view key, std::string_view value) {
    persistAnnotationToolState(key, value);
  });
  m_annotationOverlay->setFailureCallback([this](const std::string& message) {
    m_pendingDelivery.reset();
    notifyError(message);
  });
  m_annotationOverlay->setClosedCallback([this] { m_pendingDelivery.reset(); });
  m_annotationOverlay->setBackdropChangedCallback([this](const capture::ScreenshotBackdropSettings& backdrop) {
    persistScreenshotBackdrop(backdrop);
  });
  m_annotationOverlay->setFeedbackCallback([this](const std::string& message) { notifyError(message); });
  m_annotationOverlay->setFreezeCallback([this] {
    if (!annotating()) {
      return;
    }
    if (!available()) {
      notifyError("Screen capture is not available on this compositor");
      return;
    }
    // The surfaces go before the screens are held, so the still has no ink of the live annotator.
    m_annotationOverlay->hideForCapture();
    OutputOptions options = m_annotationOptions;
    options.annotate = true;
    print(
        capture_session::Target{capture_session::EachScreenTarget{}}, options,
        [this, session = m_annotationSession](bool /*delivered*/) {
          if (session == m_annotationSession && annotating()) {
            m_annotationOverlay->resumeAfterCapture();
          }
        }
    );
  });
  m_annotationOverlay->setCaptureRegionCallback([this] {
    if (!annotating()) {
      return;
    }
    if (!available()) {
      notifyError("Screen capture is not available on this compositor");
      return;
    }
    OutputOptions options = m_pendingDelivery.has_value() ? m_pendingDelivery->options : m_annotationOptions;
    options.annotate = true;
    if (m_annotationOverlay->mode() != capture::AnnotationMode::Live) {
      options.showCursor = m_annotationOverlay->cursorVisible();
    }
    m_annotationOverlay->cancel();
    beginRegionCapture(*m_renderContext, options);
  });
  m_annotationOverlay->setExportCallback([this](ScreencopyImage image, capture::AnnotationExport action) {
    if (action == capture::AnnotationExport::Done) {
      if (!m_pendingDelivery.has_value()) {
        return;
      }
      OutputOptions options = m_pendingDelivery->options;
      options.annotate = false;
      applyEditorBackdrop(options);
      const auto destPath = m_pendingDelivery->destPath;
      m_pendingDelivery.reset();
      deliver(std::move(image), options, destPath);
      return;
    }

    OutputOptions options = m_pendingDelivery.has_value() ? m_pendingDelivery->options : m_annotationOptions;
    options.copyToClipboard = action == capture::AnnotationExport::Copy;
    options.saveToFile = action == capture::AnnotationExport::Save;
    options.pipeToCommand = false;
    options.annotate = false;
    applyEditorBackdrop(options);
    const std::optional<std::filesystem::path> destPath =
        options.saveToFile ? std::optional(makeScreenshotPath(options, "annotated")) : std::nullopt;
    const bool closeOnDelivery = (action == capture::AnnotationExport::Copy && options.closeOnCopy)
                                 || (action == capture::AnnotationExport::Save && options.closeOnSave);
    deliver(
        std::move(image), options, destPath, [this, closeOnDelivery, session = m_annotationSession](bool delivered) {
          // The encode ends later: a newer editor session must stay open.
          if (delivered && closeOnDelivery && session == m_annotationSession && m_annotationOverlay != nullptr) {
            m_annotationOverlay->cancel();
          }
        }
    );
  });
}

void ScreenshotService::beginAnnotation(RenderContext& renderContext, const OutputOptions& options, bool freezeFirst) {
  m_renderContext = &renderContext;
  m_annotationOptions = options;
  m_pendingDelivery.reset();

  ensureAnnotationOverlay();
  if (m_annotationOverlay == nullptr) {
    notifyError("Render context unavailable");
    return;
  }
  m_annotationOverlay->setToolState(loadAnnotationToolState());
  m_annotationOverlay->setCursorVisible(options.showCursor);
  m_annotationOverlay->setCopyOnClose(options.copyOnClose);

  if (freezeFirst) {
    OutputOptions frozen = options;
    frozen.annotate = true;
    DeferredCall::callLaterIfAlive(m_alive, [this, frozen] {
      print(capture_session::Target{capture_session::EachScreenTarget{}}, frozen);
    });
    return;
  }

  m_annotationOverlay->setFrozenScreenshots({});
  ++m_annotationSession;
  m_annotationOverlay->begin();
}

std::expected<void, std::string> ScreenshotService::beginImageFileAnnotation(
    RenderContext& renderContext, const std::string& path, const OutputOptions& options
) {
  if (preferredCaptureOutput() == nullptr) {
    return std::unexpected("no usable output for the annotation editor");
  }
  auto image = loadImageForAnnotation(path);
  if (!image) {
    return std::unexpected(image.error());
  }

  m_renderContext = &renderContext;

  // Done writes a new screenshot file rather than overwriting the source image.
  const std::optional<std::filesystem::path> destPath =
      needsScreenshotPath(options) ? std::optional(makeScreenshotPath(options, "annotated")) : std::nullopt;
  beginImageAnnotation(std::move(*image), options, destPath);
  return {};
}

void ScreenshotService::beginImageAnnotation(
    capture::ScreenshotImage image, const OutputOptions& options, std::optional<std::filesystem::path> destPath
) {
  m_annotationOptions = options;
  ensureAnnotationOverlay();
  if (m_annotationOverlay == nullptr) {
    kLog.warn("annotate requested but no render context is available; delivering unannotated");
    deliver(std::move(image.image), options, std::move(destPath));
    return;
  }
  m_pendingDelivery = PendingDelivery{.options = options, .destPath = std::move(destPath)};
  m_annotationOverlay->setToolState(loadAnnotationToolState());
  m_annotationOverlay->setCursorVisible(options.showCursor);
  m_annotationOverlay->setCopyOnClose(options.copyOnClose);
  m_annotationOverlay->setScreenshotBackdrop(loadScreenshotBackdrop());
  ++m_annotationSession;
  m_annotationOverlay->beginImage(std::move(image), preferredCaptureOutput());
}

// The backdrop comes only from the Image-mode editor, which previews and edits it.
void ScreenshotService::applyEditorBackdrop(OutputOptions& options) const {
  if (m_annotationOverlay != nullptr && m_annotationOverlay->mode() == capture::AnnotationMode::Image) {
    options.backdrop = capture::resolveScreenshotBackdrop(m_annotationOverlay->screenshotBackdrop());
  }
}

// The editor's backdrop lives in the annotate state, next to its tool preferences.
void ScreenshotService::persistScreenshotBackdrop(const capture::ScreenshotBackdropSettings& backdrop) {
  const nlohmann::json json = {
      {"enabled", backdrop.enabled},
      {"gradient", backdrop.gradient},
      {"gradient_start", colorSpecToConfigString(backdrop.gradientStart)},
      {"gradient_end", colorSpecToConfigString(backdrop.gradientEnd)},
      {"gradient_angle", backdrop.gradientAngle},
      {"padding", backdrop.padding},
      {"corner_radius", backdrop.cornerRadius},
      {"shadow", backdrop.shadow},
      {"shadow_color", colorSpecToConfigString(backdrop.shadowColor)},
      {"shadow_opacity", backdrop.shadowOpacity},
      {"shadow_blur", backdrop.shadowBlur},
      {"shadow_offset_x", backdrop.shadowOffsetX},
      {"shadow_offset_y", backdrop.shadowOffsetY},
  };
  persistAnnotationToolState(kBackdropStateKey, json.dump());
}

capture::ScreenshotBackdropSettings ScreenshotService::loadScreenshotBackdrop() const {
  capture::ScreenshotBackdropSettings backdrop;
  const auto text = m_configService.stateString(kAnnotateStateOwner, kBackdropStateKey);
  if (!text.has_value()) {
    return backdrop;
  }
  const nlohmann::json json = nlohmann::json::parse(*text, nullptr, false);
  if (!json.is_object()) {
    return backdrop;
  }
  const auto read = [&json](const char* key, auto& out) {
    if (const auto it = json.find(key); it != json.end()) {
      try {
        out = it->get<std::remove_reference_t<decltype(out)>>();
      } catch (const nlohmann::json::exception&) {
      }
    }
  };
  const auto readColor = [&json](const char* key, ColorSpec& out) {
    if (const auto it = json.find(key); it != json.end() && it->is_string()) {
      try {
        out = colorSpecFromConfigString(it->get<std::string>());
      } catch (const std::exception&) {
      }
    }
  };
  read("enabled", backdrop.enabled);
  read("gradient", backdrop.gradient);
  readColor("gradient_start", backdrop.gradientStart);
  readColor("gradient_end", backdrop.gradientEnd);
  read("gradient_angle", backdrop.gradientAngle);
  read("padding", backdrop.padding);
  read("corner_radius", backdrop.cornerRadius);
  read("shadow", backdrop.shadow);
  readColor("shadow_color", backdrop.shadowColor);
  read("shadow_opacity", backdrop.shadowOpacity);
  read("shadow_blur", backdrop.shadowBlur);
  read("shadow_offset_x", backdrop.shadowOffsetX);
  read("shadow_offset_y", backdrop.shadowOffsetY);
  return backdrop;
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
          .actions = {"open", i18n::tr("notifications.actions.open"), "reveal",
                      i18n::tr("notifications.actions.show-in-folder")},
      }
  );
  m_savedNotifications.insert_or_assign(id, path);
}

void ScreenshotService::notifyError(const std::string& message) {
  m_notifications.addInternal(kShellNotificationAppName, "Screenshot failed", message, Urgency::Critical);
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
