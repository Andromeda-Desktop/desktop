#pragma once

#include "capture/annotation_overlay.h"
#include "capture/capture_overlay.h"
#include "capture/capture_overlay_countdown.h"
#include "capture/capture_session_owner.h"
#include "capture/screen_text.h"
#include "capture/screenshot_backdrop.h"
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
    bool skipAnnotateOnCopySave = false;
    bool closeOnCopy = true;
    bool closeOnSave = true;
    bool copyOnClose = false;
    // Adds the capture mode (region, window, ...) to the filename.
    bool appendModeSuffix = true;
    std::string pipeCommand;
    std::string directory;
    std::string filenamePattern;
    ScreenshotFormat format = ScreenshotFormat::Png;
    std::int32_t quality = 90;
    // Set from the annotation editor's backdrop panel; applied to the final image just before encoding.
    std::optional<capture::ScreenshotBackdrop> backdrop;

    bool operator==(const OutputOptions&) const = default;
  };

  ScreenshotService(
      ShellWaylandConnection& wayland, CompositorPlatform& platform, ConfigService& configService,
      NotificationManager& notifications, ClipboardService* clipboard = nullptr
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
  // freezeFirst selects the frozen annotator (screenshot-annotate); otherwise the overlay
  // starts transparent over the running desktop (annotate).
  void beginAnnotation(RenderContext& renderContext, const OutputOptions& options, bool freezeFirst);
  // Opens the annotator on an image decoded from disk, with no screencopy involved.
  // Returns the reason when the file cannot be decoded or no output can host the editor.
  [[nodiscard]] std::expected<void, std::string>
  beginImageFileAnnotation(RenderContext& renderContext, const std::string& path, const OutputOptions& options);
  [[nodiscard]] bool overlayBusy() const noexcept;

  void onOutputChange();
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
  [[nodiscard]] PollSource& pollSource() noexcept { return m_stillPort.fences(); }

private:
  // Delivery policy captured before the annotator opened, applied when the user hits Done.
  struct PendingDelivery {
    OutputOptions options{};
    std::optional<std::filesystem::path> destPath;
  };

  // capture::OverlayPort
  void show(capture_session::SessionId session, capture_session::PickMode mode, capture::HeldStill& still) override;
  void close(capture_session::SessionId session) override;
  void focus(capture_session::SessionId session) override;
  void countDown(capture_session::SessionId session, std::uint8_t seconds) override;
  void stopCountdown(capture_session::SessionId session) override;
  // capture::ClipboardPort
  [[nodiscard]] std::expected<void, std::string> offer(capture_session::SessionId session) override;
  void fill(capture_session::SessionId session, std::shared_ptr<const std::vector<std::uint8_t>> png) override;
  void end(capture_session::SessionId session) override;
  // capture::EncodePort
  void encode(
      ScreencopyImage image, const capture::CaptureJob& job, std::function<void(capture::EncodedPicture)> done
  ) override;
  // capture::FilePort
  void write(const std::filesystem::path& path, std::string bytes, std::function<void(bool ok)> done) override;
  // capture::CaptureShell
  [[nodiscard]] std::optional<std::filesystem::path>
  filePath(const capture::CaptureJob& job, const capture_session::Target& target) override;
  void shutter(const capture_session::Target& target) override;
  void pipe(const capture::CaptureJob& job, std::shared_ptr<const std::vector<std::uint8_t>> png) override;
  void saved(const std::filesystem::path& path) override;
  void failed(capture_session::SessionId session, capture_session::Failure failure, const std::string& reason) override;
  void edit(std::vector<capture::Picture> pictures, capture::CaptureJob job) override;

  void
  print(capture_session::PrintKind kind, const OutputOptions& options, std::function<void(bool delivered)> done = {});
  // A picture that the editor hands over.
  void deliver(
      ScreencopyImage image, const OutputOptions& options, std::optional<std::filesystem::path> destPath,
      std::function<void(bool delivered)> done = {}
  );
  // The session that waits for its still or for its selection.
  [[nodiscard]] std::optional<capture_session::SessionId> unpickedSession() const noexcept;
  [[nodiscard]] bool annotating() const noexcept;
  void openOverlay(
      capture::HeldView view, capture::CaptureOverlay::Setup setup, capture::CaptureOverlay::Callbacks callbacks
  );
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
  void ensureAnnotationOverlay();
  void beginImageAnnotation(
      capture::ScreenshotImage image, const OutputOptions& options, std::optional<std::filesystem::path> destPath
  );
  [[nodiscard]] capture::AnnotationToolState loadAnnotationToolState() const;
  void persistAnnotationToolState(std::string_view key, std::string_view value);
  void applyEditorBackdrop(OutputOptions& options) const;
  void persistScreenshotBackdrop(const capture::ScreenshotBackdropSettings& backdrop);
  [[nodiscard]] capture::ScreenshotBackdropSettings loadScreenshotBackdrop() const;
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
  void rememberRegion(const LogicalRect& region);
  [[nodiscard]] std::optional<LogicalRect> loadRememberedRegion() const;
  void playCaptureSound();

  ShellWaylandConnection& m_wayland;
  CompositorPlatform& m_platform;
  NotificationManager& m_notifications;
  ConfigService& m_configService;
  ClipboardService* m_clipboard = nullptr;
  std::unique_ptr<FileManager1> m_fileManager;
  // Saved files by the id of their live "Screenshot saved" notification.
  std::unordered_map<uint32_t, std::filesystem::path> m_savedNotifications;
  // Before the overlay that shows what it finds. Null when no text can be read.
  std::unique_ptr<capture::ScreenText> m_text;
  std::unique_ptr<capture::CaptureOverlay> m_overlay;
  // Set while the overlay is pickRegion()'s.
  std::function<void(std::optional<LogicalRect>)> m_regionPick;
  // Set while the overlay is a session's: from show() to close().
  std::optional<capture_session::SessionId> m_overlaySession;
  capture::HeldStill* m_overlayStill = nullptr;
  std::unique_ptr<capture::CaptureCountdown> m_countdown;
  RenderContext* m_renderContext = nullptr;
  std::unique_ptr<capture::AnnotationOverlay> m_annotationOverlay;
  std::optional<PendingDelivery> m_pendingDelivery;
  // What the open annotator was asked for.
  OutputOptions m_annotationOptions{};
  std::uint64_t m_annotationSession = 0;
  // The clipboard offers that wait for their picture.
  std::map<capture_session::SessionId, std::uint64_t> m_imageOffers;
  SoundPlayer* m_soundPlayer = nullptr;
  std::function<bool()> m_locked;
  capture::ScreenStillPort m_stillPort;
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
