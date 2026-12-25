#pragma once

#include "capture/recording_controls.h"
#include "capture/recording_drawing.h"
#include "capture/recording_trim.h"

#include <chrono>
#include <string>

struct PointerEvent;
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
  void initialize(
      WaylandConnection& wayland, const CompositorPlatform& platform, ConfigService* config,
      RenderContext* renderContext
  );
  // The recorder comes with the session bus and lives as long as this.
  void attach(ScreenRecorder& recorder);

  // After every change of the recorder's state.
  void sync();
  bool offerTrim(const std::string& file, std::chrono::nanoseconds length);
  void onOutputChange();
  // Windows moved, opened or closed.
  void onWindowsChanged();
  bool onPointerEvent(const PointerEvent& event);
  // False where they would be in the video.
  [[nodiscard]] bool controlsShown() const { return m_controls.visible(); }
  // Reads the film strip.
  [[nodiscard]] PollSource& pollSource() { return m_trim; }

private:
  void toggleDrawing();

  const CompositorPlatform* m_platform = nullptr;
  ScreenRecorder* m_recorder = nullptr;
  RecordingControls m_controls;
  RecordingDrawing m_drawing;
  RecordingTrim m_trim;
};
