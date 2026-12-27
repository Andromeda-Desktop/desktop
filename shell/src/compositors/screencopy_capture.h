#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct wl_output;
class ShellWaylandConnection;

struct LogicalRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

struct ScreencopyImage {
  int width = 0;
  int height = 0;
  bool yInvert = false;
  std::vector<std::uint8_t> rgba;
};

struct ScreencopyCapturePending;

class ScreencopyCapture {
public:
  using CompletionCallback = std::function<void(std::optional<ScreencopyImage>, std::string error)>;
  // Now: what the screen shows. AfterChange: what it shows once something on it has changed since the last picture;
  // until then the request is in flight and costs nothing.
  enum class When : std::uint8_t { Now, AfterChange };

  explicit ScreencopyCapture(ShellWaylandConnection& wayland);
  ~ScreencopyCapture();

  [[nodiscard]] bool available() const noexcept;
  [[nodiscard]] bool busy() const noexcept { return m_busy; }
  [[nodiscard]] ShellWaylandConnection& wayland() noexcept { return m_wayland; }

  void capture(
      wl_output* output, std::optional<LogicalRect> region, bool overlayCursor, CompletionCallback onComplete,
      When when = When::Now
  );
  void cancelInFlight();

  void fail(std::string message);
  void finish(ScreencopyImage image);
  void destroyPending();

private:
  ShellWaylandConnection& m_wayland;
  bool m_busy = false;
  CompletionCallback m_onComplete;
  std::unique_ptr<ScreencopyCapturePending> m_pending;
};
