#pragma once

#include "capture/capture_overlay.h"
#include "capture/capture_overlay_countdown.h"
#include "capture/capture_preview_ui.h"
#include "capture/capture_session_owner.h"
#include "capture/markup_client.h"
#include "capture/page_capture.h"
#include "capture/screen_text.h"
#include "capture/screenshot_settings.h"
#include "capture/still_port.h"
#include "config/config_types.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class ClipboardService;
class CompositorPlatform;
class ConfigService;
class IpcService;
class FileManager1;
class NotificationManager;
class RenderContext;
class SessionBus;
class ShellWaylandConnection;
class SoundPlayer;
struct KeyboardEvent;
struct PointerEvent;
struct wl_output;

namespace noctalia::cli {
  struct Command;
} // namespace noctalia::cli

// The screenshot entry points and what the capture session needs from the shell. The session itself is
// capture::CaptureSession's.
class ScreenshotService : private capture::OverlayPort,
                          private capture::PagePort,
                          private capture::ClipboardPort,
                          private capture::EncodePort,
                          private capture::FilePort,
                          private capture::CaptureShell {
public:
  struct OutputOptions {
    bool saveToFile = true;
    bool copyToClipboard = false;
    bool pipeToCommand = false;
    bool confirmRegion = false;
    bool rememberLastRegion = false;
    bool showCursor = false;
    bool annotate = false;
    bool showPreview = true;
    bool skipAnnotateOnCopySave = false;
    // Adds the capture mode (region, window, ...) to the filename.
    bool appendModeSuffix = true;
    std::string pipeCommand;
    std::string directory;
    std::string filenamePattern;
    ScreenshotFormat format = ScreenshotFormat::Png;
    std::int32_t quality = 90;

    bool operator==(const OutputOptions&) const = default;
  };

  // The shell's render context at this moment, or null.
  using RenderContextSource = std::function<RenderContext*()>;
  // Opens Settings at the row of this config key.
  using OpenSettingsEntry = std::function<void(const std::string& key)>;

  ScreenshotService(
      ShellWaylandConnection& wayland, CompositorPlatform& platform, ConfigService& configService,
      NotificationManager& notifications, RenderContextSource renderContext, OpenSettingsEntry openSettingsEntry,
      ClipboardService* clipboard = nullptr
  );
  ~ScreenshotService();

  [[nodiscard]] bool available() const noexcept;

  void captureFullscreen(const OutputOptions& options, wl_output* output = nullptr);
  void captureFullscreenInteractive(RenderContext& renderContext, const OutputOptions& options);
  void beginRegionCapture(RenderContext& renderContext, const OutputOptions& options);
  // The selection screen over the live desktop, for other features: onPicked gets the area, or nothing if cancelled.
  void pickRegion(RenderContext& renderContext, std::function<void(std::optional<LogicalRect>)> onPicked);
  void beginFullscreenCapture(RenderContext& renderContext, const OutputOptions& options);
  // The held screens with the capture bar, where what to take is chosen.
  void beginBarCapture(RenderContext& renderContext, const OutputOptions& options);
  // The held screens with a frame over the text to copy. An open screenshot changes to it.
  void beginTextCapture(RenderContext& renderContext);
  [[nodiscard]] bool overlayBusy() const noexcept;

  void onOutputChange();
  // For an idle moment after the start, so that the first screenshot builds nothing.
  void prepare() { m_stillPort.prepare(); }
  // A screenshot that waits for its picture or its selection ends without a word.
  void onSessionLocked();
  // Releases every held screen and ends every read; the render context and the text reader must still live.
  void shutdown();

  [[nodiscard]] bool onPointerEvent(const PointerEvent& event);
  [[nodiscard]] bool onKeyboardEvent(const KeyboardEvent& event);
  [[nodiscard]] bool ownsSurface(const wl_surface* surface) const noexcept;

  [[nodiscard]] static OutputOptions outputOptionsFromConfig(const Config& config);

  void registerIpc(IpcService& ipc, const ConfigService& configService);

  void setSoundPlayer(SoundPlayer* soundPlayer);
  // The saved-screenshot notification shows the file in its folder through FileManager1 on this bus.
  void setSessionBus(SessionBus* bus);
  // Text can be copied from the screen from now on, until shutdown(). `copied` runs with the text that was read.
  void setTextReader(picture_text::Client& reader, std::function<void(PictureTextRead)> copied);
  // Whether the session is locked: no screenshot starts then.
  void setLockedProbe(std::function<bool()> locked) { m_locked = std::move(locked); }
  // A whole page scrolls by itself: the screen must neither dim nor lock from idleness. `changed` runs when that does.
  [[nodiscard]] bool pageScrolling() const noexcept { return m_pageScrolling; }
  void setPageScrollingChanged(std::function<void()> changed) { m_pageScrollingChanged = std::move(changed); }
  // What the shell's dock and bars take of a screen's lower end: the capture bar and the countdown stand above it.
  void setBottomTakenProbe(capture::BottomTaken taken) { m_bottomTaken = std::move(taken); }
  void setCornerTakenProbe(capture::CornerTakenProbe taken) { m_preview.setCornerTakenProbe(std::move(taken)); }
  void setRenderContext(RenderContext* renderContext) {
    m_renderContext = renderContext;
    m_preview.setRenderContext(renderContext);
  }
  [[nodiscard]] PollSource& pollSource() noexcept { return m_stillPort.fences(); }

private:
  // capture::OverlayPort
  void prepare(capture_session::SessionId session, capture_session::PickMode mode) override;
  void show(capture_session::SessionId session, capture::HeldStill& still) override;
  void close(capture_session::SessionId session) override;
  void focus(capture_session::SessionId session) override;
  void countDown(capture_session::SessionId session, std::uint8_t seconds) override;
  void stopCountdown(capture_session::SessionId session) override;
  // capture::PagePort
  [[nodiscard]] std::unique_ptr<capture::GrowingPage>
  grow(const capture_session::PageTarget& target, std::function<void(capture::PageResult)> done) override;
  // capture::ClipboardPort
  [[nodiscard]] std::expected<void, std::string> offer(capture_session::SessionId session) override;
  void fill(capture_session::SessionId session, std::shared_ptr<const std::vector<std::uint8_t>> png) override;
  void end(capture_session::SessionId session) override;
  // capture::EncodePort
  void encode(
      std::shared_ptr<const ScreencopyImage> image, const capture::CaptureJob& job,
      std::function<void(capture::EncodedPicture)> done
  ) override;
  // capture::FilePort
  void write(const std::filesystem::path& path, std::string bytes, std::function<void(bool ok)> done) override;
  // capture::CaptureShell
  [[nodiscard]] std::optional<std::filesystem::path>
  filePath(const capture::CaptureJob& job, const capture_session::Target& target) override;
  void shutter(const capture_session::Target& target) override;
  void pipe(const capture::CaptureJob& job, std::shared_ptr<const std::vector<std::uint8_t>> png) override;
  void saved(
      capture_session::SessionId session, const capture::CaptureJob& job, const std::filesystem::path& path
  ) override;
  void stillAhead() override;
  void stillOver() override;
  void previewReady(
      capture_session::SessionId session, const capture::CaptureJob& job,
      std::shared_ptr<const ScreencopyImage> image, double scale, bool copyPending,
      const std::optional<std::string>& copyError
  ) override;
  void previewEncoded(
      capture_session::SessionId session, bool copied, std::shared_ptr<const std::vector<std::uint8_t>> png
  ) override;
  void failed(capture_session::SessionId session, capture_session::Failure failure, const std::string& reason) override;
  void edit(std::vector<capture::Picture> pictures, capture::CaptureJob job) override;

  void
  print(capture_session::PrintKind kind, const OutputOptions& options, std::function<void(bool delivered)> done = {});
  // A picture that the mark-up window hands back.
  void deliver(
      ScreencopyImage image, const OutputOptions& options, std::optional<std::filesystem::path> destPath,
      std::function<void(bool delivered)> done = {}
  );
  // The session that waits for its still or for its selection.
  [[nodiscard]] std::optional<capture_session::SessionId> unpickedSession() const noexcept;
  void openOverlay(capture::CaptureOverlay::Setup setup, capture::CaptureOverlay::Callbacks callbacks);
  // What the overlay says for the session that it was shown for.
  void picked(
      capture_session::SessionId session, const capture_session::Target& target, capture::ConfirmAction action,
      std::uint8_t delay
  );
  // What the capture bar's Options changed: kept in the settings, and applied to the session.
  void changed(capture_session::SessionId session, const capture::BarSettings& next);
  [[nodiscard]] capture::BarSettings barSettings(const OutputOptions& options) const;
  void cancelCapture();
  void dropRegionPick();
  void readHeld(const std::string& output, std::function<void(std::optional<ScreencopyImage>)> done);
  void captureAllOutputs(const OutputOptions& options);
  void captureWindow(std::string identifier, const OutputOptions& options);
  // Opens the picture in the mark-up window; what it gives back goes where `options` says. `options.annotate` is false
  // for a picture that is on disk already.
  void markUp(
      ScreencopyImage image, std::string title, const OutputOptions& options,
      std::optional<std::filesystem::path> destPath, std::function<void(bool delivered)> done = {}
  );
  // The window could not open.
  void unmarked(
      ScreencopyImage image, const OutputOptions& options, std::optional<std::filesystem::path> destPath,
      std::function<void(bool delivered)> done
  );
  // The window had opened, and its picture never came back.
  void marksLost(
      ScreencopyImage image, std::string title, const OutputOptions& options,
      std::optional<std::filesystem::path> destPath
  );
  [[nodiscard]] std::expected<void, std::string> markUpScreen(OutputOptions options);
  // A picture from disk; Done saves a new one beside the screenshots.
  [[nodiscard]] std::expected<void, std::string> markUpFile(const std::string& path, OutputOptions options);
  [[nodiscard]] wl_output* preferredCaptureOutput() const;
  // The ext_foreign_toplevel_handle_v1 identifier of the focused window: compositor window id (Hyprland mapping or
  // exact identity backend), else the wlr activated toplevel matched by title and app id. Exact-identity backends fail
  // explicitly while the id join is pending instead of falling back to the title join.
  [[nodiscard]] std::expected<std::string, std::string> resolveFocusedCaptureTarget() const;
  [[nodiscard]] std::filesystem::path outputDirectory(const OutputOptions& options) const;
  [[nodiscard]] std::filesystem::path
  makeScreenshotPath(const OutputOptions& options, const std::string& labelBase) const;
  void notifySaved(const std::filesystem::path& path);
  void notifyError(const std::string& message);
  void copyFromPreview(capture::CapturePreviewUi::PictureSource source);
  void editFromPreview(capture::CapturePreviewUi::PictureSource source);
  void rememberRegion(const LogicalRect& region);
  [[nodiscard]] std::optional<LogicalRect> loadRememberedRegion() const;
  void playCaptureSound();

  ShellWaylandConnection& m_wayland;
  CompositorPlatform& m_platform;
  NotificationManager& m_notifications;
  ConfigService& m_configService;
  RenderContextSource m_renderContextSource;
  OpenSettingsEntry m_openSettingsEntry;
  ClipboardService* m_clipboard = nullptr;
  std::unique_ptr<FileManager1> m_fileManager;
  // Saved files by the id of their live "Screenshot saved" notification.
  std::unordered_map<uint32_t, std::filesystem::path> m_savedNotifications;
  // Opens the mark-up window again, by the id of the notification that offers it.
  std::unordered_map<uint32_t, std::function<void()>> m_unfinished;
  // Before the overlay that shows what it finds. Null when no text can be read.
  std::unique_ptr<capture::ScreenText> m_text;
  std::unique_ptr<capture::CaptureOverlay> m_overlay;
  // Set while the overlay is pickRegion()'s.
  std::function<void(std::optional<LogicalRect>)> m_regionPick;
  // Set while the overlay is a session's: from prepare() to close(), and its still from show().
  std::optional<capture_session::SessionId> m_overlaySession;
  capture::HeldStill* m_overlayStill = nullptr;
  std::unique_ptr<capture::CaptureCountdown> m_countdown;
  RenderContext* m_renderContext = nullptr;
  std::unique_ptr<capture::MarkupClient> m_markup;
  // The clipboard offers that wait for their picture.
  std::map<capture_session::SessionId, std::uint64_t> m_imageOffers;
  SoundPlayer* m_soundPlayer = nullptr;
  std::function<bool()> m_locked;
  capture::BottomTaken m_bottomTaken;
  capture::CapturePreviewUi m_preview;
  capture::ScreenStillPort m_stillPort;
  // The page that grows; it clears this when it goes.
  capture::PageCapture* m_page = nullptr;
  bool m_pageScrolling = false;
  std::function<void()> m_pageScrollingChanged;
  // After everything that its ports use: it ends its session first.
  capture::CaptureSession m_capture;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};

struct ScreenshotIpcRequest {
  ScreenshotService::OutputOptions options;
  std::string target; // screenshot-fullscreen target / annotate path; empty when omitted
};

// Applies `noctalia msg <command>` flags on top of `base` (the [shell.screenshot] snapshot).
// The error string is the complete IPC response: an "error: ...\n" line, or the help text.
// `pipe_command` as argv: shell-style quoting, no expansion, no shell. The screenshot path reaches the command in
// ANDROMEDA_SCREENSHOT_PATH. Empty on an empty or unbalanced command.
[[nodiscard]] std::vector<std::string> screenshotPipeArgv(std::string_view command);

[[nodiscard]] std::expected<ScreenshotIpcRequest, std::string> parseScreenshotIpcRequest(
    const noctalia::cli::Command& command, std::string_view args, ScreenshotService::OutputOptions base,
    std::optional<std::string_view> callerCwd
);
