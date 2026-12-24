#pragma once

#include "core/timer_manager.h"
#include "wayland/glass_surface.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "shell/osd/osd_reveal.h"
#include "wayland/layer_surface.h"
#include "ui/signal.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class ConfigService;
class CompositorPlatform;
class IpcService;
struct PointerEvent;
class Box;
class Button;
class Flex;
class Glyph;
class Label;
class ProgressBar;
class RenderContext;
class WaylandConnection;
struct WaylandOutput;
struct wl_output;
struct wl_surface;

enum class OsdKind : std::uint8_t {
  Volume,
  Microphone,
  Brightness,
  Wifi,
  Bluetooth,
  PowerProfile,
  Caffeine,
  NightLight,
  Dnd,
  LockKeys,
  KeyboardLayout,
  Media,
  MediaVolume,
  Privacy,
  KeyboardBacklight,
  Accessibility,
  Custom
};

struct OsdContent {
  OsdKind kind = OsdKind::Volume;
  std::string icon;
  std::string value;
  float progress = 0.0F;
  bool showProgress = true;
  bool overLimit = false;
  bool inactive = false;
  // With an undo the OSD has an Undo button and stays component.toast.undo_timeout_ms, longer while the pointer is on it.
  std::function<void()> undo = {};
};

// Custom OSD as requested by plugins and the osd-show IPC command. No progress hides the bar;
// a given progress is clamped to [0, 1].
[[nodiscard]] OsdContent
customOsdContent(std::string icon, std::string value, std::optional<double> progress, bool inactive);

class OsdOverlay {
public:
  OsdOverlay();
  ~OsdOverlay();

  OsdOverlay(const OsdOverlay&) = delete;
  OsdOverlay& operator=(const OsdOverlay&) = delete;

  void initialize(
      WaylandConnection& wayland, CompositorPlatform& platform, ConfigService* config, RenderContext* renderContext
  );
  void registerIpc(IpcService& ipc);
  void onOutputChange();
  void onConfigReload();
  void requestLayout();
  void requestRedraw();

  // The center island takes an OSD (returns true) when it can show it; the overlay surface stays hidden then.
  void setIsland(std::function<bool(const OsdContent&)> show, std::function<bool()> visible);
  void show(const OsdContent& content);
  // Runs the undo of the OSD on screen, once. False when none shows.
  bool pressUndo();
  bool onPointerEvent(const PointerEvent& event);
  [[nodiscard]] bool isEnabled() const noexcept;

  // True while any instance is on screen or animating into view. Callers use this to correct
  // already-visible content in place without popping up a fresh OSD.
  [[nodiscard]] bool isVisible() const;

private:
  struct SurfaceMargins {
    std::int32_t top = 0;
    std::int32_t right = 0;
    std::int32_t bottom = 0;
    std::int32_t left = 0;
  };

  struct Instance {
    wl_output* output = nullptr;
    std::int32_t scale = 1;
    float uiLayoutScale = 1.0F;
    // sceneRoot must be destroyed before `animations` — ~Node() calls cancelForOwner().
    AnimationManager animations;
    std::unique_ptr<Node> sceneRoot;
    InputDispatcher input;
    Button* undo = nullptr;
    bool pointed = false; // the pointer is on Undo, which holds the OSD
    std::unique_ptr<LayerSurface> surface;
    GlassSurface glass; // after surface: destroyed first
    Signal<>::ScopedConnection glassConn;
    // The compositor draws the card tint, so the background paints no fill.
    bool compositorTint = false;
    wl_surface* wlSurface = nullptr;

    Node* card = nullptr;
    Flex* row = nullptr;
    Box* background = nullptr;
    Glyph* glyph = nullptr;
    Label* value = nullptr;
    ProgressBar* progress = nullptr;
    float progressValueMinWidth = 0.0F;
    std::optional<float> levelTarget;
    float level = 0.0F; // on screen now
    AnimationManager::Id levelAnim = 0;
    OsdReveal reveal;
    // What runs in reveal.state(): the show or the hide spring in animId, or the hold.
    AnimationManager::Id animId = 0;
    bool leaving = false; // the last spring in animId is a hide
    Timer hold;
    // The compositor scales and fades the card on the reveal's springs; without it the shell only fades it.
    bool compositorMotion = false;
    bool contentWaits = false; // for the content gate
    AnimationManager::Id contentFade = 0;
    float appliedCornerRadiusScale = -1.0F;
  };

  [[nodiscard]] SurfaceMargins surfaceMarginsForPosition(const std::string& position) const;
  [[nodiscard]] std::vector<std::string> osdMonitors() const;
  [[nodiscard]] bool shouldRenderOnOutput(const WaylandOutput& output) const;
  void ensureSurfaces();
  void destroySurfaces();
  void setEnabledOverride(bool enabled);
  void prepareFrame(Instance& inst, bool needsUpdate, bool needsLayout);
  void buildScene(Instance& inst, std::uint32_t width, std::uint32_t height);
  void updateInstanceContent(Instance& inst);
  void updateBlurRegion(Instance& inst) const;
  void moveLevel(Instance& inst, float level);
  void moveCard(Instance& inst, bool shown, std::function<void()> onDone);
  void fadeContent(Instance& inst, bool in);
  void runReveal(Instance& inst, OsdReveal::Cmd cmd);
  void startHold(Instance& inst);

  WaylandConnection* m_wayland = nullptr;
  CompositorPlatform* m_platform = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  std::function<bool(const OsdContent&)> m_islandShow;
  std::function<bool()> m_islandVisible;
  OsdContent m_content;
  std::function<void()> m_undo;
  std::string m_lastPosition;
  std::string m_lastOrientation;
  bool m_lastShowProgress = true;
  float m_lastLayoutScale = 1.0F;
  float m_lastCornerRadiusScale = 1.0F;
  std::vector<std::string> m_lastMonitorSelectors;
  bool m_followFocusedOutput = false;
  wl_output* m_targetOutput = nullptr;
  std::optional<bool> m_runtimeEnabledOverride;
  bool m_lastConfiguredEnabled = true;
  std::vector<std::unique_ptr<Instance>> m_instances;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
