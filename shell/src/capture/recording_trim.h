#pragma once

#include "capture/recording_state.h"
#include "capture/recording_strip.h"
#include "core/poll_source.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "wayland/glass_surface.h"
#include "wayland/layer_surface.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct PointerEvent;
class Box;
class CompositorPlatform;
class ConfigService;
class Flex;
class Image;
class InputArea;
class Node;
class RenderContext;
class Segmented;
class WaylandConnection;

// The panel after Stop, in the corner of the screen: a film strip of the recording, whose ends are dragged to shorten
// it, and saving that part as a video or a GIF. The whole recording is on the disk already, so the panel may go by
// itself.
class RecordingTrim final : public PollSource {
public:
  struct Recording {
    std::string file;
    std::chrono::nanoseconds length{};
  };
  using Save = std::function<void(const std::string& file, recording::Range range, recording::ExportFormat format)>;

  ~RecordingTrim() override;

  void initialize(
      WaylandConnection& wayland, const CompositorPlatform& platform, ConfigService* config,
      RenderContext* renderContext, Save save, std::function<void()> left
  );
  // `left` runs when the panel goes and nothing was saved with it.
  // Takes the place of an earlier one.
  void show(Recording recording);
  void hide();
  bool onPointerEvent(const PointerEvent& event);
  [[nodiscard]] bool visible() const noexcept { return m_surface != nullptr; }
  [[nodiscard]] float bottomTaken(wl_output* output) const noexcept;
  [[nodiscard]] float rightTaken(wl_output* output) const noexcept;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

public:
  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

private:
  enum class Grab : std::uint8_t { None, From, To, Both };

  void prepareFrame();
  void build();
  void placeStrip();
  void drag(float x);
  void leave();
  void close();
  [[nodiscard]] float uiScale() const;
  [[nodiscard]] float stripWidth() const;
  [[nodiscard]] double shareAt(float x) const;

  WaylandConnection* m_wayland = nullptr;
  const CompositorPlatform* m_platform = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  wl_output* m_output = nullptr;
  Save m_save;
  std::function<void()> m_left;
  bool m_savedPart = false;
  Recording m_recording;
  // The part that is kept, as shares of the length.
  double m_from = 0.0;
  double m_to = 1.0;
  Grab m_grab = Grab::None;
  // Where in the frame it was taken.
  double m_grabOffset = 0.0;
  recording::ExportFormat m_format = recording::ExportFormat::Video;
  std::unique_ptr<RecordingStrip> m_reader;
  // The pictures side by side, in the pixels of the texture.
  std::vector<std::uint8_t> m_pixels;
  int m_pixelWidth = 0;
  int m_pixelHeight = 0;
  bool m_pixelsChanged = false;
  Timer m_timeout;
  bool m_leaving = false;
  // Destroyed in reverse order: the scene before the animations (~Node cancels its animations), the surface last.
  std::unique_ptr<LayerSurface> m_surface;
  GlassSurface m_glass;
  AnimationManager m_animations;
  std::unique_ptr<Node> m_root;
  InputDispatcher m_inputDispatcher;
  Signal<>::ScopedConnection m_glassConn;
  Flex* m_card = nullptr;
  Node* m_strip = nullptr;
  Image* m_film = nullptr;
  Box* m_before = nullptr;
  Box* m_after = nullptr;
  Box* m_frame = nullptr;
  InputArea* m_area = nullptr;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
