#pragma once

#include "core/signal.h"
#include "wayland/glass_surface.h"
#include "render/animation/animation_manager.h"
#include "render/core/shared_texture_cache.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "shell/auth/clock_depth.h"
#include "shell/auth/clock_glass_sync.h"
#include "shell/auth/picture_depth.h"
#include "shell/desktop/desktop_widget_factory.h"
#include "shell/desktop/widget_layout.h"
#include "shell/desktop_layer/desktop_widgets_controller.h"
#include "shell/desktop_layer/edit/drop_frame.h"
#include "shell/desktop/wallpaper_mask.h"
#include "wallpaper/wallpaper_depth.h"
#include "wayland/drag_icon_surface.h"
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

// A right click on a widget.
struct DesktopWidgetMenuRequest {
  std::string id;
  LayerSurface& surface;
  wl_output* output = nullptr;
  // On the surface.
  float x = 0.0F;
  float y = 0.0F;
  std::uint32_t serial = 0;
  // The name of what the widget itself adds to its menu.
  std::optional<std::string> own;
};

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
  // The wallpapers whose foreground may stand in front of a widget shown now, sorted.
  [[nodiscard]] std::vector<std::string> depthWallpapers() const;
  // Runs when depthWallpapers() changes.
  void setDepthWallpapersChanged(std::function<void()> callback) { m_onDepthWallpapers = std::move(callback); }
  // A wallpaper's mask may have been made.
  void onDepthMasksChanged();
  // What the maker of the masks says of a wallpaper; nullopt when masks cannot be made here.
  using DepthStatus = std::function<std::optional<WallpaperDepth::Status>(const std::string& picture)>;
  void setDepthStatus(DepthStatus status) { m_depthStatus = std::move(status); }
  // Why nothing stands in front of a widget that asks for it, as an i18n key; empty when something does, or it does not
  // ask.
  [[nodiscard]] std::string_view depthNote(std::string_view id) const;
  // Runs when a depthNote() may have changed.
  void setDepthNoteChanged(std::function<void()> callback) { m_onDepthNote = std::move(callback); }
  using SettingWriter = std::function<void(const std::string& id, const std::string& key, WidgetSettingValue value)>;
  void setWidgetSettingWriter(SettingWriter writer) { m_writeSetting = std::move(writer); }
  bool dropFilesAt(wl_output* output, float x, float y, const std::vector<std::filesystem::path>& paths);
  // What a hand on a widget does outside edit mode. Places are box centres in a screen's logical px.
  struct Handling {
    // Where a widget dropped there would lie; nullopt when nothing can move it there.
    std::function<std::optional<desktop_widgets::DropTarget>(const std::string& id, const std::string& screen, float x, float y)>
        preview;
    std::function<void(const std::string& id, const std::string& screen, float x, float y)> drop;
    std::function<void(const DesktopWidgetMenuRequest& request)> menu;
    // The surface of a widget goes away, and a menu on it must.
    std::function<void(const LayerSurface& surface)> surfaceGone;
  };
  void setHandling(Handling handling) { m_handling = std::move(handling); }
  // Runs what the widget itself added to its menu.
  void runMenuAction(const std::string& id);
  // While on, widgets take no keyboard and a widget that changes place glides there.
  void setEditing(bool editing);
  // Holds a widget centred at (x, y) on a screen, wherever the layout puts it, until endLift().
  void lift(const std::string& id, const std::string& screen, float x, float y);
  // Holds a widget at the size and place of `placed`, until endLift().
  void stretch(const desktop_widgets::PlacedWidget& placed);
  void endLift(DskSurfaceClient::Curve curve);
  // The corner radius of what a widget draws; nullopt when it draws no body.
  [[nodiscard]] std::optional<float> cornerRadiusOf(const std::string& id) const;
  [[nodiscard]] const DesktopWidgetFactory* factory() const noexcept { return m_factory.get(); }
  // The still wallpaper of a screen, for what of it stands in front; no wallpaper where nothing can.
  [[nodiscard]] ClockBackdrop pictureUnder(const WaylandOutput& output) const;

private:
  struct DropTargetRelease {
    WaylandConnection* wayland;
    void operator()(wl_surface* surface) const;
  };

  struct DesktopWidgetInstance {
    DesktopWidgetInstance() = default;
    DesktopWidgetInstance(const DesktopWidgetInstance&) = delete;
    DesktopWidgetInstance& operator=(const DesktopWidgetInstance&) = delete;
    ~DesktopWidgetInstance() {
      if (host != nullptr && host->m_handling.surfaceGone && surface != nullptr) {
        host->m_handling.surfaceGone(*surface);
      }
      if (host != nullptr && surface != nullptr) {
        host->forgetDrag(surface->wlSurface());
      }
    }

    DesktopWidgetsHost* host = nullptr;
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
    // While something may stand in front of its pictures.
    std::unique_ptr<PictureDepth> pictureDepth;
    float intrinsicWidth = 0.0F;
    float intrinsicHeight = 0.0F;
    // A frame laid it out for its surface.
    bool laidOut = false;
    // Its handle is held: it is drawn to its box as it was laid out, for a layout of a card at each new size takes
    // longer than a frame.
    bool stretched = false;
    // Where it still shows from, relative to its new place; the next frame starts it moving.
    std::optional<std::pair<float, float>> glideFrom;
    DskSurfaceClient::Curve glideCurve = DskSurfaceClient::Curve::SpringStandard;
    // The input region last set.
    std::optional<std::vector<InputRect>> input;
    // The content region last set; nullopt: the whole surface.
    std::optional<std::vector<InputRect>> content;
  };

  struct Lift {
    std::string id;
    std::string screen;
    float x = 0.0F;
    float y = 0.0F;
    // The widget as its handle holds it.
    std::optional<desktop_widgets::PlacedWidget> sized = std::nullopt;
  };

  [[nodiscard]] bool isStretched(const DesktopWidgetInstance& instance) const;

  // A left button held on a widget; past the slop it is a drag.
  struct Press {
    std::string id;
    wl_surface* surface = nullptr;
    // Where the surface lay on its output as it was pressed: the pointer's positions count from there until the release.
    float originX = 0.0F;
    float originY = 0.0F;
    float x = 0.0F;
    float y = 0.0F;
    // From the box centre to the pointer.
    float grabX = 0.0F;
    float grabY = 0.0F;
    // On the surface itself.
    float localX = 0.0F;
    float localY = 0.0F;
    std::uint32_t serial = 0;
    bool dragging = false;
    std::optional<desktop_widgets::DropTarget> drop;
  };

  // The widget as it shows now: at its place, or where it is held.
  [[nodiscard]] desktop_widgets::PlacedWidget lifted(const desktop_widgets::PlacedWidget& placed) const;
  [[nodiscard]] float contentScaleOf(const desktop_widgets::PlacedWidget& placed) const;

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
  // Later widgets lie over earlier ones, a lifted one over all.
  void syncStacking();
  void createInstance(const desktop_widgets::PlacedWidget& placed, const WaylandOutput& output);
  // Gives the shown widget its new settings; false when it has to be made anew.
  bool restyle(DesktopWidgetInstance& instance, const desktop_widgets::PlacedWidget& placed);
  void buildScene(DesktopWidgetInstance& instance);
  void prepareFrame(DesktopWidgetInstance& instance, bool needsUpdate, bool needsLayout);
  // A key on the surface with the keyboard; false when it is not one of this host's.
  bool onKeyboardEvent(wl_surface* surface, const KeyboardEvent& event);
  static void redrawAfterInput(DesktopWidgetInstance& instance);
  [[nodiscard]] DesktopWidgetInstance* findInstance(const std::string& id);
  // True when the event moves a widget and does not go to it.
  bool dragEvent(DesktopWidgetInstance& instance, const PointerEvent& event);
  // Takes the pressed file, if a file was pressed, along to another window.
  bool dragFile(DesktopWidgetInstance& instance);
  void moveDrag(DesktopWidgetInstance& instance, float x, float y);
  void endDrag(bool drop);
  // The dragged surface goes without a release.
  void forgetDrag(const wl_surface* surface);
  // Only what a widget draws takes the pointer; the rest of its box belongs to the desktop under it.
  static void syncInput(DesktopWidgetInstance& instance, std::vector<InputRect> input);
  // Where the surface paints: glass over the clear rest may sample the stored blur of the wallpaper.
  void syncContent(DesktopWidgetInstance& instance, std::optional<std::vector<InputRect>> content);
  // Coverage of the wallpaper as drawn on the output with this key; empty (full resolution) if the output is unknown.
  [[nodiscard]] TextureCoverage wallpaperMaskCoverage(const std::string& outputName) const;
  // Re-targets every mask after output geometry or the wallpaper fill mode may have changed.
  void refreshWallpaperMasks();
  // Checks a pending mask against its wallpaper once both are decoded; erases the entry if they do not match.
  void validateWallpaperMask(const std::string& outputName);
  void onWallpaperMaskTextureChanged(const std::string& outputName);
  void updateWallpaperMask(DesktopWidgetInstance& instance);
  // The still wallpaper under the widget; none for one that nothing stands in front of.
  [[nodiscard]] ClockBackdrop backdropOf(const DesktopWidgetInstance& instance, const WaylandOutput& output) const;
  // Cuts what of the wallpaper stands in front of the widget's pictures out of them, where they are now.
  void syncPictureDepth(DesktopWidgetInstance& instance, const WaylandOutput& output, Renderer& renderer);
  // Sends the clock's glass and what of the wallpaper stands in front of it.
  void syncClockGlass(DesktopWidgetInstance& instance, const WaylandOutput& output, Renderer& renderer);
  void syncDepthWallpapers();

  WaylandConnection* m_wayland = nullptr;
  ShownWallpapers* m_wallpaper = nullptr;
  Signal<>::ScopedConnection m_wallpaperConn;
  std::function<void()> m_onDepthWallpapers;
  DepthStatus m_depthStatus;
  std::function<void()> m_onDepthNote;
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
  Handling m_handling;
  std::optional<Press> m_press;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  std::unique_ptr<desktop_edit::DropFrameSurface> m_dropFrame;
  // Of a file on its way out.
  std::unique_ptr<DragIconSurface> m_dragIcon;
  std::vector<std::unique_ptr<DesktopWidgetInstance>> m_instances;
  std::unordered_map<std::string, LoadedWallpaperMask> m_wallpaperMasks;
};
