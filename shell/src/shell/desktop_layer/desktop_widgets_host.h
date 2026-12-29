#pragma once

#include "core/signal.h"
#include "wayland/glass_surface.h"
#include "render/animation/animation_manager.h"
#include "render/core/shared_texture_cache.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "shell/auth/clock_depth.h"
#include "shell/auth/clock_glass_sync.h"
#include "shell/desktop/desktop_widget_factory.h"
#include "shell/desktop_layer/desktop_widgets_controller.h"
#include "shell/desktop/wallpaper_mask.h"
#include "wayland/layer_surface.h"
#include "widgets/placed_widgets.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class ConfigService;
class DesktopGlassClock;
class RenderContext;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;
struct WaylandOutput;
struct wl_output;
struct wl_surface;

class DesktopWidgetsHost {
public:
  DesktopWidgetsHost() = default;
  ~DesktopWidgetsHost();

  void initialize(const DesktopWidgetServices& services);
  void show(std::vector<desktop_widgets::PlacedWidget> widgets);
  void hide();
  void rebuild(std::vector<desktop_widgets::PlacedWidget> widgets);
  // Destroy and recreate every plugin-backed instance so its Luau runtime is re-seeded.
  // Needed because plugin-level settings live outside the widget snapshot, so syncInstances()
  // cannot see them change.
  void reloadPluginWidgets();
  void onOutputChange();
  // Makes every widget's surface again, above the others of the desktop layer.
  void restack();
  void onSecondTick();
  // True when a live widget renders a value that changes every second.
  [[nodiscard]] bool wantsSecondTicks() const;
  void requestUpdate();
  void requestLayout();
  void requestRedraw();
  void setWallpaperMasks(const OutputWallpaperMaskMap& masks);
  bool onPointerEvent(const PointerEvent& event);
  // The wallpapers whose foreground may stand in front of a clock shown now, sorted.
  [[nodiscard]] std::vector<std::string> depthWallpapers() const;
  // Runs when depthWallpapers() changes.
  void setDepthWallpapersChanged(std::function<void()> callback) { m_onDepthWallpapers = std::move(callback); }
  // A wallpaper's mask may have been made.
  void onDepthMasksChanged();
  using SettingWriter = std::function<void(const std::string& id, const std::string& key, WidgetSettingValue value)>;
  void setWidgetSettingWriter(SettingWriter writer) { m_writeSetting = std::move(writer); }
  bool dropFilesAt(wl_output* output, float x, float y, const std::vector<std::filesystem::path>& paths);
  // While on, widgets take no keyboard and a widget that changes place glides there.
  void setEditing(bool editing);
  // Holds a widget centred at (x, y) on a screen, wherever the layout puts it, until endLift().
  void lift(const std::string& id, const std::string& screen, float x, float y);
  void endLift(DskSurfaceClient::Curve curve);
  // The corner radius of what a widget draws; nullopt when it draws no body.
  [[nodiscard]] std::optional<float> cornerRadiusOf(const std::string& id) const;
  [[nodiscard]] const DesktopWidgetFactory* factory() const noexcept { return m_factory.get(); }

private:
  struct DropTargetRelease {
    WaylandConnection* wayland;
    void operator()(wl_surface* surface) const;
  };

  struct DesktopWidgetInstance {
    desktop_widgets::PlacedWidget placed;
    wl_output* output = nullptr;
    std::unique_ptr<LayerSurface> surface;
    GlassSurface glass; // after surface: destroyed first
    // Takes drops while it is set.
    std::unique_ptr<wl_surface, DropTargetRelease> dropTarget;
    AnimationManager animations;
    InputDispatcher inputDispatcher;
    std::unique_ptr<Node> sceneRoot;
    Signal<>::ScopedConnection glassConn;
    Node* transformNode = nullptr;
    std::unique_ptr<DesktopWidget> widget;
    bool card = false;
    // The widget, when it is a glass clock; the two below are set with it.
    DesktopGlassClock* clock = nullptr;
    std::unique_ptr<ClockDepth> clockDepth;
    std::unique_ptr<ClockGlassSync> clockGlass;
    float intrinsicWidth = 0.0F;
    float intrinsicHeight = 0.0F;
    // Where it still shows from, relative to its new place; the next frame starts it moving.
    std::optional<std::pair<float, float>> glideFrom;
    DskSurfaceClient::Curve glideCurve = DskSurfaceClient::Curve::SpringStandard;
  };

  struct Lift {
    std::string id;
    std::string screen;
    float x = 0.0F;
    float y = 0.0F;
  };

  // The widget as it shows now: at its place, or where it is held.
  [[nodiscard]] desktop_widgets::PlacedWidget lifted(const desktop_widgets::PlacedWidget& placed) const;

  struct LoadedWallpaperMask {
    OutputWallpaperMask descriptor;
    SharedTextureCache::Lease mask;
    // Held until the mask's source dimensions have been checked against the wallpaper's.
    SharedTextureCache::Lease wallpaper;
    bool validated = false;
    // Counts texture changes; it goes into WallpaperMaskDrawParams::revision.
    std::uint32_t revision = 0;
  };

  void syncInstances();
  void createInstance(const desktop_widgets::PlacedWidget& placed, const WaylandOutput& output);
  // Gives the shown widget its new settings; false when it has to be made anew.
  bool restyle(DesktopWidgetInstance& instance, const desktop_widgets::PlacedWidget& placed);
  void buildScene(DesktopWidgetInstance& instance);
  void prepareFrame(DesktopWidgetInstance& instance, bool needsUpdate, bool needsLayout);
  // A key on the surface with the keyboard; false when it is not one of this host's.
  bool onKeyboardEvent(wl_surface* surface, const KeyboardEvent& event);
  static void redrawAfterInput(DesktopWidgetInstance& instance);
  [[nodiscard]] DesktopWidgetInstance* findInstance(const std::string& id);
  // Coverage of the wallpaper as drawn on the output with this key; empty (full resolution) if the output is unknown.
  [[nodiscard]] TextureCoverage wallpaperMaskCoverage(const std::string& outputName) const;
  // Re-targets every mask after output geometry or the wallpaper fill mode may have changed.
  void refreshWallpaperMasks();
  // Checks a pending mask against its wallpaper once both are decoded; erases the entry if they do not match.
  void validateWallpaperMask(const std::string& outputName);
  void onWallpaperMaskTextureChanged(const std::string& outputName);
  void updateWallpaperMask(DesktopWidgetInstance& instance);
  // Sends the clock's glass and what of the wallpaper stands in front of it.
  void syncClockGlass(DesktopWidgetInstance& instance, const WaylandOutput& output, Renderer& renderer);
  void syncDepthWallpapers();

  WaylandConnection* m_wayland = nullptr;
  ShownWallpapers* m_wallpaper = nullptr;
  Signal<>::ScopedConnection m_wallpaperConn;
  std::function<void()> m_onDepthWallpapers;
  SettingWriter m_writeSetting;
  std::vector<std::string> m_depthWallpapers;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  SharedTextureCache* m_textureCache = nullptr;
  std::unique_ptr<DesktopWidgetFactory> m_factory;
  DesktopWidgetKeys* m_keys = nullptr;
  std::vector<desktop_widgets::PlacedWidget> m_widgets;
  bool m_visible = false;
  bool m_editing = false;
  std::optional<Lift> m_lift;
  std::vector<std::unique_ptr<DesktopWidgetInstance>> m_instances;
  std::unordered_map<std::string, LoadedWallpaperMask> m_wallpaperMasks;
};
