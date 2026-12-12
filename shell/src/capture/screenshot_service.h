#pragma once

#include "capture/annotation_overlay.h"
#include "capture/freeze_sequence.h"
#include "capture/screenshot_backdrop.h"
#include "capture/screenshot_capture.h"
#include "capture/screenshot_region_overlay.h"
#include "capture/toplevel_thumbnail_capture.h"
#include "config/config_types.h"
#include "core/latest_request.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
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

class ScreenshotService {
public:
  struct OutputOptions {
    bool saveToFile = true;
    bool copyToClipboard = false;
    bool pipeToCommand = false;
    bool freezeScreen = false;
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
  // The region overlay over the live desktop, for other features: onPicked gets the selection, or nothing if cancelled.
  void pickRegion(RenderContext& renderContext, std::function<void(std::optional<LogicalRect>)> onPicked);
  void beginFullscreenCapture(RenderContext& renderContext, const OutputOptions& options);
  // freezeFirst selects the frozen annotator (screenshot-annotate); otherwise the overlay
  // starts transparent over the running desktop (annotate).
  void beginAnnotation(RenderContext& renderContext, const OutputOptions& options, bool freezeFirst);
  // Opens the annotator on an image decoded from disk, with no screencopy involved.
  // Returns the reason when the file cannot be decoded or no output can host the editor.
  [[nodiscard]] std::expected<void, std::string>
  beginImageFileAnnotation(RenderContext& renderContext, const std::string& path, const OutputOptions& options);
  [[nodiscard]] bool overlayBusy() const noexcept;

  void onOutputChange();

  [[nodiscard]] bool onPointerEvent(const PointerEvent& event);
  [[nodiscard]] bool onKeyboardEvent(const KeyboardEvent& event);
  [[nodiscard]] bool ownsSurface(const wl_surface* surface) const noexcept;
  // Seat modifier change; refreshes the gesture cursor without pointer motion.
  void onModifiersChanged();

  [[nodiscard]] static OutputOptions outputOptionsFromConfig(const Config& config);

  void registerIpc(IpcService& ipc, const ConfigService& configService);

  void setSoundPlayer(SoundPlayer* soundPlayer);
  // The saved-screenshot notification shows the file in its folder through FileManager1 on this bus.
  void setSessionBus(SessionBus* bus);

private:
  struct PendingCapture {
    wl_output* output = nullptr;
    std::optional<LogicalRect> region;
    OutputOptions outputOptions{};
    std::optional<std::filesystem::path> destPath;
  };

  struct AllOutputCaptureTarget {
    wl_output* output = nullptr;
    std::string label;
  };

  struct AllOutputsBatch {
    OutputOptions options{};
    std::vector<AllOutputCaptureTarget> targets;
    std::vector<capture::FrozenScreenshot> frames;
    std::size_t next = 0;
  };

  struct GlobalRegionCaptureTarget {
    wl_output* output = nullptr;
    LogicalRect localRegion{};
  };

  struct GlobalRegionBatch {
    OutputOptions options{};
    LogicalRect globalRegion{};
    std::vector<GlobalRegionCaptureTarget> targets;
    struct Piece {
      wl_output* output = nullptr;
      LogicalRect localRegion{};
      capture::ScreenshotImage image;
    };
    std::vector<Piece> pieces;
    std::size_t next = 0;
  };

  enum class FreezeTarget : std::uint8_t { Region, Annotation };

  struct FreezeRequest {
    wl_output* output = nullptr;
  };

  // Delivery policy captured before the annotator opened, applied when the user hits Done.
  struct PendingDelivery {
    OutputOptions options{};
    std::optional<std::filesystem::path> destPath;
  };

  void captureOutput(
      wl_output* output, std::optional<LogicalRect> region, const std::string& labelBase, const OutputOptions& options,
      int pathSuffix = 0
  );
  void captureWindow(ext_foreign_toplevel_handle_v1* handle, const OutputOptions& options);
  void ensureRegionOverlay();
  void startRegionOverlay(RenderContext& renderContext);
  void startFullscreenOverlay(RenderContext& renderContext);
  void beginFreezeCapture();
  void startNextFreezeCapture(std::uint64_t generation);
  void onFreezeFrameCaptured(
      std::uint64_t generation, FreezeRequest request, std::optional<capture::ScreenshotImage> image,
      const std::string& error
  );
  void finishFreezeCapture();
  void abortFreezeCapture(const std::string& message);
  void cancelRegionCapture();
  void ensureAnnotationOverlay();
  void beginImageAnnotation(
      capture::ScreenshotImage image, const OutputOptions& options, std::optional<std::filesystem::path> destPath
  );
  [[nodiscard]] capture::AnnotationToolState loadAnnotationToolState() const;
  void persistAnnotationToolState(std::string_view key, std::string_view value);
  void deliverFrozenRegion(LogicalRect region, wl_output* output, const OutputOptions& options);
  void deliverFrozenGlobalRegion(LogicalRect globalRegion, const OutputOptions& options);
  void captureGlobalRegion(LogicalRect globalRegion, const OutputOptions& options);
  void completeFullscreenSelection(wl_output* output, const OutputOptions& options);
  void startNextGlobalRegionCapture();
  void onGlobalRegionFrameCaptured(
      wl_output* output, LogicalRect localRegion, std::optional<capture::ScreenshotImage> image,
      const std::string& error
  );
  void finishGlobalRegionBatch();
  void cancelGlobalRegionBatch();
  void startNextQueuedCapture();
  void captureAllOutputs(const OutputOptions& options);
  void startNextAllOutputsCapture();
  void onAllOutputsFrameCaptured(
      wl_output* output, const std::string& label, std::optional<capture::ScreenshotImage> image,
      const std::string& error
  );
  void finishAllOutputsBatch();
  void cancelAllOutputsBatch();
  void deliverCaptureResult(
      capture::ScreenshotImage image, const OutputOptions& options, std::optional<std::filesystem::path> destPath
  );
  // Encodes and saves on BlockingPool, then copies, pipes and notifies here; `done` gets whether any output worked.
  void finishDelivery(
      ScreencopyImage image, const OutputOptions& options, std::optional<std::filesystem::path> destPath,
      std::function<void(bool delivered)> done = {}
  );
  void applyEditorBackdrop(OutputOptions& options) const;
  void persistScreenshotBackdrop(const capture::ScreenshotBackdropSettings& backdrop);
  [[nodiscard]] capture::ScreenshotBackdropSettings loadScreenshotBackdrop() const;
  void onCaptureComplete(
      std::optional<capture::ScreenshotImage> image, const std::string& error, const OutputOptions& options,
      std::optional<std::filesystem::path> destPath
  );
  [[nodiscard]] wl_output* preferredCaptureOutput() const;
  // Focused window: compositor window id (Hyprland mapping or exact identity backend), else the
  // wlr activated toplevel matched by title and app id. Exact-identity backends fail explicitly
  // while the id join is pending instead of falling back to the title join.
  [[nodiscard]] std::expected<ext_foreign_toplevel_handle_v1*, std::string> resolveFocusedCaptureTarget() const;
  [[nodiscard]] std::filesystem::path outputDirectory(const OutputOptions& options) const;
  [[nodiscard]] std::filesystem::path
  makeScreenshotPath(const OutputOptions& options, const std::string& labelBase, int suffix = 0) const;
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
  ScreenshotCapture m_capture;
  ToplevelThumbnailCapture m_toplevelCapture;
  std::unique_ptr<capture::ScreenshotRegionOverlay> m_regionOverlay;
  std::vector<PendingCapture> m_captureQueue;
  std::unique_ptr<AllOutputsBatch> m_allOutputsBatch;
  std::unique_ptr<GlobalRegionBatch> m_globalRegionBatch;
  RequestEpoch m_batchEpoch;
  OutputOptions m_regionOutputOptions{};
  std::function<void(std::optional<LogicalRect>)> m_regionPick;
  RenderContext* m_regionRenderContext = nullptr;
  bool m_regionFullscreenPick = false;
  std::vector<capture::FrozenScreenshot> m_frozenScreenshots;
  std::unique_ptr<capture::AnnotationOverlay> m_annotationOverlay;
  freeze_capture::Sequence<FreezeRequest> m_freeze;
  std::optional<PendingDelivery> m_pendingDelivery;
  FreezeTarget m_freezeTarget = FreezeTarget::Region;
  SoundPlayer* m_soundPlayer = nullptr;
  // Screenshot paths whose save job runs now.
  std::unordered_set<std::string> m_savingPaths;
  std::uint64_t m_annotationSession = 0;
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
