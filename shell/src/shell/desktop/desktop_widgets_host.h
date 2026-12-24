#pragma once

#include "wayland/glass_surface.h"
#include "render/animation/animation_manager.h"
#include "render/core/shared_texture_cache.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "shell/desktop/desktop_widget_factory.h"
#include "shell/desktop/desktop_widgets_controller.h"
#include "shell/desktop/wallpaper_mask.h"
#include "wayland/layer_surface.h"
#include "ui/signal.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class ConfigService;
class RenderContext;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;
struct WaylandOutput;
struct wl_output;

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
  void onSecondTick();
  // True when a live widget renders a value that changes every second.
  [[nodiscard]] bool wantsSecondTicks() const;
  void requestUpdate();
  void requestLayout();
  void requestRedraw();
  void setWallpaperMasks(const OutputWallpaperMaskMap& masks);
  bool onPointerEvent(const PointerEvent& event);

private:
  struct DesktopWidgetInstance {
    desktop_widgets::PlacedWidget placed;
    wl_output* output = nullptr;
    std::unique_ptr<LayerSurface> surface;
    GlassSurface glass; // after surface: destroyed first
    AnimationManager animations;
    InputDispatcher inputDispatcher;
    std::unique_ptr<Node> sceneRoot;
    Signal<>::ScopedConnection glassConn;
    Node* transformNode = nullptr;
    std::unique_ptr<DesktopWidget> widget;
    bool card = false;
    float intrinsicWidth = 0.0F;
    float intrinsicHeight = 0.0F;
  };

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

  WaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  SharedTextureCache* m_textureCache = nullptr;
  std::unique_ptr<DesktopWidgetFactory> m_factory;
  DesktopWidgetKeys* m_keys = nullptr;
  std::vector<desktop_widgets::PlacedWidget> m_widgets;
  bool m_visible = false;
  std::vector<std::unique_ptr<DesktopWidgetInstance>> m_instances;
  std::unordered_map<std::string, LoadedWallpaperMask> m_wallpaperMasks;
};
