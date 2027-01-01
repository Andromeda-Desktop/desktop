#pragma once

#include "core/latest_request.h"
#include "render/animation/animation_manager.h"
#include "render/core/texture_handle.h"
#include "render/scene/input_dispatcher.h"
#include "shell/desktop_layer/edit/widget_edit_session.h"
#include "shell/desktop_layer/edit/widget_edit_view.h"
#include "shell/desktop/widget_layout.h"
#include "shell/editor/editor_chrome.h"
#include "core/signal.h"
#include "wayland/layer_surface.h"
#include "widgets/placed_widgets.h"
#include "widgets/setting_spec.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class ConfigService;
class DesktopTools;
class DesktopWidget;
class DesktopWidgetsHost;
class Input;
class Node;
class RenderContext;
class RenderTarget;
class ShownWallpapers;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;

// Edit mode on screen, one surface per screen: input becomes the session's events, its effects are carried out here.
class WidgetEditOverlay {
public:
  struct Screen {
    std::string key;
    // Where the output lies among all outputs, its logical size, and the part no bar or dock takes, in output px.
    float originX = 0.0F;
    float originY = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
    desktop_widgets::WidgetBox usable;
    // Where the bar, the gallery and the panels may lie: the whole output where the compositor shows only the desktop
    // while it is arranged, else the usable part.
    desktop_widgets::WidgetBox controls;

    bool operator==(const Screen& other) const {
      return key == other.key && originX == other.originX && originY == other.originY && width == other.width
          && height == other.height && usable.x == other.usable.x && usable.y == other.usable.y
          && usable.width == other.usable.width && usable.height == other.usable.height && controls.x == other.controls.x
          && controls.y == other.controls.y && controls.width == other.controls.width
          && controls.height == other.controls.height;
    }
  };

  struct Services {
    WaylandConnection& wayland;
    RenderContext& renderContext;
    ConfigService* config = nullptr;
    ShownWallpapers* wallpaper = nullptr;
    DesktopWidgetsHost& host;
    desktop_widgets::WidgetLayout& layout;
  };

  struct Actions {
    // Writes the layout; false when it could not be written.
    std::function<bool()> save;
    // Edit mode is over and its surfaces are gone.
    std::function<void()> ended;
    // The lock screen side of the editor, with the same tab open.
    std::function<void(std::optional<editor::Tab>)> showLockScreen;
    // Its first frame is drawn.
    std::function<void()> shown;
  };

  WidgetEditOverlay(Services services, Actions actions);
  ~WidgetEditOverlay();

  WidgetEditOverlay(const WidgetEditOverlay&) = delete;
  WidgetEditOverlay& operator=(const WidgetEditOverlay&) = delete;

  // `tab`: what the tools show; `fromLockScreen`: they stand where the lock screen's stood.
  void enter(
      std::vector<Screen> screens, std::optional<editor::Tab> tab = editor::Tab::Widgets, bool fromLockScreen = false
  );
  // In edit mode: the settings of one widget.
  void showSettings(const std::string& id);
  void done();
  void locked();
  // The layout could not be written, also when that shows only after the save returned.
  void saveFailed();
  [[nodiscard]] bool isOpen() const noexcept;

  // Before the layout drops these screens.
  void screenRemoved(const std::string& key);
  // After the layout took its screens again.
  void setScreens(std::vector<Screen> screens);
  void configReloaded(std::vector<GridWidgetState> widgets, std::int32_t schemaVersion);
  void requestLayout();

  bool onPointerEvent(const PointerEvent& event);
  void onKeyboardEvent(const KeyboardEvent& event);

private:
  struct OverlaySurface;
  struct Preview;

  struct Press {
    std::string screen;
    std::optional<desktop_edit::ViewItem> item;
    float x = 0.0F;
    float y = 0.0F;
    bool dragging = false;
  };

  struct Pointer {
    std::string screen;
    float x = 0.0F;
    float y = 0.0F;
  };

  void dispatch(const desktop_edit::Event& event);
  void apply(const desktop_edit::Effect& effect, std::vector<desktop_edit::Event>& follow);
  void finish();
  void refresh();
  // Everything on the surface is drawn anew; a plain layout request only moves what a drag moves.
  static void invalidate(OverlaySurface& surface);

  void syncSurfaces();
  void createSurface(const Screen& screen);
  void restyle(OverlaySurface& surface);
  void prepareFrame(OverlaySurface& surface);
  void draw(OverlaySurface& surface);
  // `all` holds every close button, also the ones the held widget covers now.
  void drawWidgets(OverlaySurface& surface, Node& parent, const desktop_edit::View& all);
  void placeDrag(OverlaySurface& surface);
  [[nodiscard]] std::vector<std::string> dragScreens() const;
  void drawGallery(OverlaySurface& surface, Node& parent);
  void placeGallery(OverlaySurface& surface);
  void drawPopover(OverlaySurface& surface, Node& parent);
  // Builds or drops the style panel, and says what it needs of the view.
  [[nodiscard]] std::optional<desktop_edit::PanelInput> syncStylePanel(OverlaySurface& surface);
  void placeStylePanel(OverlaySurface& surface);
  void drawFocusRing(OverlaySurface& surface, Node& parent);
  void updateGlass(OverlaySurface& surface);
  // Glass above the editor (bar, dock) keeps its stored backdrop where the editor draws nothing.
  void updateContentRegion(OverlaySurface& surface);
  void tabShown(std::optional<editor::Tab> tab);

  void openGallery();
  void updateOffers();
  void schedulePreviews();
  void renderPreviews();
  void renderPreview(Preview& preview);
  [[nodiscard]] std::vector<float> tileWidths() const;

  [[nodiscard]] OverlaySurface* surfaceFor(const std::string& key) const;
  [[nodiscard]] const Screen* screenAt(float x, float y) const;
  [[nodiscard]] float uiScale() const;
  [[nodiscard]] std::vector<std::string> widgetOrder(const std::string& screen) const;
  [[nodiscard]] std::optional<std::string> selectedId() const;
  [[nodiscard]] std::vector<desktop_widgets::WidgetSize> sizesOf(const std::string& id) const;
  [[nodiscard]] const GridWidgetState* savedWidget(const std::string& id) const;
  [[nodiscard]] const std::vector<settings::WidgetSettingSpec>& styleSpecsOf(const std::string& id) const;
  // The surface whose style panel is open.
  [[nodiscard]] OverlaySurface* styleSurface() const;
  [[nodiscard]] std::string placeText(const std::string& id) const;

  // True when the tools took the event.
  bool toolsPointer(OverlaySurface& surface, const PointerEvent& event);
  void press(OverlaySurface& surface, const PointerEvent& event);
  void motion(OverlaySurface& surface, const PointerEvent& event);
  void release(OverlaySurface& surface, const PointerEvent& event);
  void beginDrag(const Screen& screen);
  void moveDrag();
  // The one end of a press: its drag is dropped where it is (`drop`) or put back, and the widget's lift ends with it.
  std::optional<Press> endPress(bool drop);
  [[nodiscard]] OverlaySurface* typingSurface() const;
  void click(const desktop_edit::ViewItem& item, const std::string& screen);

  void activate(const desktop_edit::FocusStop& stop, const std::string& screen);
  void moveFocus(bool backwards);
  void setSearchFocus(OverlaySurface* surface);
  void closePopover();
  void openWidget(const std::string& id);
  void openStyle(const std::string& id);
  void closeStyle();
  // One step back, or on again.
  void walkHistory(bool on);
  // From the style panel. What the setting holds when a larger clock had no room.
  std::optional<double> changeSetting(const std::string& key, WidgetSettingValue value);
  void settleSetting(const std::string& key);
  // True when the panel took the key.
  bool styleKey(OverlaySurface& surface, const KeyboardEvent& event);
  void resizeSelected(desktop_widgets::WidgetSize size);
  void addOffer(int index, const std::string& screen);
  // False without room.
  bool addOffer(const desktop_edit::Offer& offer, const std::string& screen);
  // The keys go to the words on the Text tab.
  void typeWords();
  bool addWidget(std::string_view type);
  void tidyUp(const std::string& screen);
  void announce(const std::string& text) const;

  Services m_services;
  Actions m_actions;
  desktop_edit::State m_state;
  std::unique_ptr<DesktopTools> m_tools;
  // The lock screen's tools stood where these come.
  bool m_inPlace = false;
  bool m_drawn = false;
  std::vector<Screen> m_screens;
  // The ui scale the previews are drawn at.
  float m_scale = 1.0F;
  std::vector<std::unique_ptr<OverlaySurface>> m_surfaces;

  std::optional<Press> m_press;
  Pointer m_pointer;
  // The pointer moved in a drag and the next frame has not placed it yet.
  bool m_dragPending = false;
  // The widget being dragged out of the gallery, under the pointer.
  std::optional<Pointer> m_ghost;
  std::string m_ghostKey;
  // The screen of the last press or key action: the one the keyboard walks.
  std::string m_activeScreen;
  // The surface whose frame is being prepared: it draws right after and asks for no other one.
  OverlaySurface* m_preparing = nullptr;

  std::optional<desktop_edit::FocusStop> m_focus;
  bool m_keyboardFocus = false;
  std::optional<desktop_edit::ViewItem> m_hover;

  desktop_edit::GalleryFilter m_filter = desktop_edit::GalleryFilter::ForYou;
  std::string m_query;
  float m_scroll = 0.0F;
  float m_chipScroll = 0.0F;
  std::vector<desktop_edit::PluginKind> m_plugins;
  std::vector<std::string> m_available;
  std::vector<desktop_edit::GalleryFilter> m_filters;
  std::vector<desktop_edit::Offer> m_offers;
  std::unordered_map<std::string, std::unique_ptr<Preview>> m_previews;
  bool m_previewsPending = false;

  // The settings last asked for: every frame of an open popover or panel asks again, and a font list is long.
  struct StyleSpecs {
    std::string id;
    std::unordered_map<std::string, WidgetSettingValue> settings;
    DesktopSpot spot;
    std::vector<settings::WidgetSettingSpec> specs;
  };
  mutable std::optional<StyleSpecs> m_styleSpecs;
  // Said once while a slider pushes on.
  bool m_noRoomSaid = false;
  // Which way a lifted widget goes home.
  bool m_refused = false;
  LatestRequest m_tidyRequest;
  // Expires when edit mode ends: deferred work of a session does not reach the next.
  std::shared_ptr<int> m_session;
};
