#pragma once

#include "compositors/screencopy_capture.h"
#include "core/timer_manager.h"

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

class ShellWaylandConnection;
struct ToplevelThumbnailCapturePending;
struct ext_foreign_toplevel_handle_v1;

namespace capture {
  [[nodiscard]] std::optional<ScreencopyImage> makeToplevelThumbnail(
      std::span<const std::uint8_t> pixels, int width, int height, std::uint32_t format, int maxWidth, int maxHeight,
      std::int32_t transform
  );

  enum class ToplevelCaptureSource : std::uint8_t {
    // andromeda_toplevel_thumbnail_manager_v1: the compositor renders and reads back at most the bounds.
    Bounded,
    // ext_foreign_toplevel_image_capture_source_manager_v1: the window's full pixel size.
    FullSize,
  };
  // Bounded captures use the compositor's bounded source when it offers one; native-size captures (zero bounds) and
  // compositors without it use the full-size source.
  [[nodiscard]] ToplevelCaptureSource
  toplevelCaptureSource(bool boundedSourceOffered, int maxWidth, int maxHeight) noexcept;
}

// One-shot snapshots from an ext-foreign-toplevel handle: positive bounds downscale; zero bounds keep native size.
class ToplevelThumbnailCapture {
public:
  using CompletionCallback = std::function<void(std::optional<ScreencopyImage>, std::string error)>;

  explicit ToplevelThumbnailCapture(ShellWaylandConnection& wayland);
  ~ToplevelThumbnailCapture();

  [[nodiscard]] bool available() const noexcept;
  [[nodiscard]] bool busy() const noexcept { return m_pending != nullptr; }
  void capture(ext_foreign_toplevel_handle_v1* handle, int maxWidth, int maxHeight, CompletionCallback onComplete);
  void cancelInFlight();

private:
  friend struct ToplevelThumbnailCapturePending;
  void fail(std::string message);
  void finish(ScreencopyImage image);

  ShellWaylandConnection& m_wayland;
  std::unique_ptr<ToplevelThumbnailCapturePending> m_pending;
  CompletionCallback m_onComplete;
  Timer m_timeout;
};
