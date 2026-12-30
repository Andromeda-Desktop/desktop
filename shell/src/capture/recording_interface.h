#pragma once

#include "capture/recording_controls.h"
#include "capture/recording_drawing.h"
#include "capture/recording_trim.h"

#include <chrono>
#include <functional>
#include <string>
#include <vector>

struct PointerEvent;
struct wl_callback;
class CompositorPlatform;
class ConfigService;
class PollSource;
class RenderContext;
class ScreenRecorder;
class WaylandConnection;

// What the user sees of a recording: its controls while it runs, drawing on the screen, and shortening it after Stop.
// Follows ScreenRecorder and tells it what was pressed; keeps no state of the recording itself.
class RecordingInterface {
public:
  ~RecordingInterface();

  void initialize(
      WaylandConnection& wayland, const CompositorPlatform& platform, ConfigService* config,
      RenderContext* renderContext
  );
  // The recorder comes with the session bus and lives as long as this.
  void attach(ScreenRecorder& recorder);
  void setControlsVisibilityCallback(std::function<void()> callback) { m_onControlsChanged = std::move(callback); }

  // After every change of the recorder's state.
  void sync();
  bool offerTrim(const std::string& file, std::chrono::nanoseconds length);
  void onOutputChange();
  // Windows moved, opened or closed.
  void onWindowsChanged();
  bool onPointerEvent(const PointerEvent& event);
  // False where they would be in the video.
  [[nodiscard]] bool controlsShown() const { return m_controls.visible(); }
  [[nodiscard]] float bottomRightTaken(wl_output* output) const noexcept { return m_trim.bottomTaken(output); }
  [[nodiscard]] float rightTaken(wl_output* output) const noexcept { return m_trim.rightTaken(output); }
  // Reads the film strip.
  [[nodiscard]] PollSource& pollSource() { return m_trim; }

private:
  void toggleDrawing();
  void hideTrimThen(std::function<void()> ready);
  static void onTrimHidden(void* data, wl_callback* callback, std::uint32_t serial);

  WaylandConnection* m_wayland = nullptr;
  const CompositorPlatform* m_platform = nullptr;
  ScreenRecorder* m_recorder = nullptr;
  std::function<void()> m_onControlsChanged;
  wl_callback* m_trimSync = nullptr;
  std::vector<std::function<void()>> m_afterTrimHide;
  RecordingControls m_controls;
  RecordingDrawing m_drawing;
  RecordingTrim m_trim;
};
