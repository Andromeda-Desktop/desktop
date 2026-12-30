#pragma once

#include "config/config_types.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "lockscreen/lockscreen_settings.h"
#include "render/animation/animation_manager.h"
#include "render/core/shared_texture_cache.h"
#include "shell/lockscreen/lock_alert.h"
#include "shell/lockscreen/lock_cards.h"
#include "shell/lockscreen/lock_editor_bar.h"
#include "shell/lockscreen/lock_editor_free.h"
#include "shell/lockscreen/lock_editor_gallery.h"
#include "shell/lockscreen/lock_editor_wallpaper.h"
#include "shell/auth/clock_glass_sync.h"
#include "shell/auth/clock_placer.h"
#include "shell/lockscreen/lock_editor_slots.h"
#include "shell/auth/auth_column.h"
#include "ui/dialogs/layer_popup_host.h"
#include "wallpaper/wallpaper_depth.h"
#include "wayland/layer_surface.h"

#include <functional>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

class ConfigService;
class DesktopWidgetFactory;
struct DesktopWidgetRuntimeServices;
class ImageNode;
class Label;
class LockScreen;
class Node;
class RectNode;
class RenderContext;
class WallpaperNode;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;

// The lock screen editor (DESIGN.md "Lock screen v2", mock section 2): a full-screen Overlay layer surface that previews
// the lock screen while the session is unlocked, with the editor bar on top. It edits a draft; Done writes the draft to
// the config and Escape drops it. It never runs on the session-lock surface.
class LockEditor {
public:
  LockEditor() = default;
  ~LockEditor();

  LockEditor(const LockEditor&) = delete;
  LockEditor& operator=(const LockEditor&) = delete;

  void initialize(
      WaylandConnection& wayland, ConfigService* config, RenderContext* renderContext, SharedTextureCache* textureCache,
      LockScreen* lockScreen, const DesktopWidgetRuntimeServices& widgetServices
  );
  // Opens on the output under the pointer. No-op while open.
  void open();
  // Drops the draft.
  void close();
  [[nodiscard]] bool isOpen() const noexcept { return m_surface != nullptr; }
  // Called with true once the editor surface exists and with false when it closes.
  void setOpenChangedCallback(std::function<void(bool)> callback) { m_openChanged = std::move(callback); }
  // Called with the wallpaper whose depth the preview wants, or with an empty path when it wants none.
  void setDepthWallpaperCallback(std::function<void(const std::string&)> callback) {
    m_depthWallpaperChanged = std::move(callback);
  }
  // A depth mask may have been made for the previewed wallpaper.
  void onDepthMasksChanged();

  // The editor's surface as the parent of a file dialog.
  [[nodiscard]] std::optional<LayerPopupParentContext> popupParentContextForSurface(Surface* surface) const;

  bool onPointerEvent(const PointerEvent& event);
  void onKeyboardEvent(const KeyboardEvent& event);

private:
  void prepareFrame(bool needsUpdate, bool needsLayout);
  void buildScene(float width, float height);
  void layoutScene(float width, float height);
  void applyWallpaper();
  void layoutGlass(float width, float height);
  // A panel that just opened fades in and grows from 96 % on the open spring.
  void animatePanels();
  using Focus = std::variant<
      LockEditorBar::Hit, LockEditorGallery::Hit, LockEditorSlots::Hit, LockEditorFree::Hit, LockEditorWallpaper::Hit>;
  void activate(LockEditorBar::Hit hit);
  // x >= 0: an axis bar value under the pointer; else step moves an axis 1/20 of its range.
  void activateGallery(LockEditorGallery::Hit hit, float x = -1.0F, int step = 0);
  // Stretch handle drag to (x, y): the nearest Size step.
  void stretchClock(float x, float y);
  // x = the pointer for a slider press; a key press (x < 0) steps the slider by `step`.
  void activateWallpaper(LockEditorWallpaper::Hit hit, float x, int step = 0);
  // The folder the pictures come from.
  [[nodiscard]] std::string wallpaperFolder() const;
  void loadWallpaperItems();
  // A file from a dialog is added to the wallpapers and picked; a folder is what the panel lists from then on.
  void chooseWallpaperFile();
  void chooseWallpaperFolder();
  // Finds out, once per file, whether the picked video decodes on the GPU (State::softwareVideo).
  void checkPickedVideo();
  // keyboard = opened by a key: the focus moves into the opened panel.
  void activateSlots(LockEditorSlots::Hit hit, bool keyboard);
  void closePanels();
  // Free mode: the lock widgets of this output as boxes; add, select, move by arrows (resize with Ctrl), Delete.
  void loadFreeItems(float width, float height);
  void activateFree(LockEditorFree::Hit hit);
  void nudgeFree(int dx, int dy, bool big, bool resize);
  void saveFree();
  // A layout pick drops this output's Free widgets: it asks first (rulebook 9.10) while there are any.
  [[nodiscard]] bool hasFreeWidgets() const;
  void pickLayout(int index);
  void closeAlert(bool confirm);
  // The draft widget list as the row shows it: an empty list in Split = that layout's own row.
  [[nodiscard]] std::vector<std::string> shownWidgets() const;
  void setFocus(const Focus& focus);
  [[nodiscard]] LockscreenConfig previewConfig() const;
  void moveFocus(int step);
  void save();
  void refresh();
  void startClock();

  WaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  SharedTextureCache* m_textureCache = nullptr;
  LockScreen* m_lockScreen = nullptr;

  std::unique_ptr<LayerSurface> m_surface;
  ClockDepth m_clockDepth{WallpaperDepth::defaultCacheDir()};
  ClockGlassSync m_clockGlass{&m_clockDepth};
  ClockPlacer m_clockPlacer{WallpaperDepth::defaultCacheDir()};
  // The last path told to m_depthWallpaperChanged.
  std::string m_depthWallpaper;
  void reportDepthWallpaper(std::string path);
  std::function<void(const std::string&)> m_depthWallpaperChanged;
  AnimationManager m_animations;
  std::unique_ptr<Node> m_root;
  WallpaperNode* m_wallpaper = nullptr;
  RectNode* m_dim = nullptr;
  Label* m_themeNotice = nullptr;
  AuthColumn m_auth;
  LockEditorBar m_bar;
  LockEditorBar::State m_draft;
  LockEditorGallery m_gallery;
  LockEditorGallery::State m_clock;
  // The axis bar under a held pointer; -1 = none.
  int m_clockDrag = -1;
  // Stretch handle drag: the pressed point and the clock size (logical px) at the press; the drag scales the size by
  // the pointer's distance from the slot's top-left corner and snaps it to a Size step.
  bool m_stretchDrag = false;
  float m_stretchFromX = 0.0F;
  float m_stretchFromY = 0.0F;
  float m_stretchBase = 0.0F;
  // The clock size the last layout placed, in logical px.
  float m_clockPx = 0.0F;
  LockEditorWallpaper m_wallpaperPanel;
  LockEditorWallpaper::State m_wall;
  std::vector<LockEditorWallpaper::Item> m_wallItems;
  std::unordered_map<std::string, bool> m_softwareVideos;
  // The Blur or Dim slider under a held pointer button.
  LockEditorWallpaper::Target m_wallDrag = LockEditorWallpaper::Target::None;
  // Each control writes its own key on Done, so an untouched slider keeps the saved value.
  bool m_wallPicked = false;
  // lockscreen.wallpaper_directory as drafted: empty is the desktop's folder.
  std::string m_wallDirectory;
  bool m_blurEdited = false;
  bool m_dimEdited = false;
  // Wheel and touchpad travel not yet turned into a row (in 1/120 notches).
  int m_wallScroll = 0;
  LockCards m_cards;
  LockEditorSlots m_slots;
  LockEditorSlots::State m_slotState;
  // Draft lockscreen.widgets; written on Done only after an edit (an untouched empty list stays empty).
  std::vector<std::string> m_widgets;
  bool m_widgetsEdited = false;
  // Builds the Free boxes' live widgets (the lock's own widget types and services).
  std::unique_ptr<DesktopWidgetFactory> m_widgetFactory;
  LockEditorFree m_free;
  LockEditorFree::State m_freeState;
  bool m_freeLoaded = false;
  bool m_freeEdited = false;
  AuthRect m_freeDragStart;
  // Confirmed layout change: Done removes this output's Free widgets.
  bool m_freeDiscard = false;
  // A layout was picked in this session; without one Done keeps the saved layout (custom shows as Centered).
  bool m_layoutPicked = false;
  LockAlert m_alert;
  int m_pendingLayout = -1;
  bool m_focusReported = false;
  Signal<wl_surface*, bool>::ScopedConnection m_focusConnection;
  bool m_alertConfirmFocus = false;
  lock_free::Zones m_zones;
  float m_width = 0.0F;
  float m_height = 0.0F;
  float m_scale = 1.0F;

  std::string m_connector;
  std::uint32_t m_outputName = 0;
  std::string m_wallpaperPath;
  // The blurred picture, as the lock composes it.
  SharedTextureRequest m_blurredRequest;
  SharedTextureCache::Lease m_wallpaperLease;
  // The image unblurred: what the lock shows at rest.
  SharedTextureCache::Lease m_sharpLease;
  // The lock rests sharp, and the preview shows it so (not while the Blur setting is being changed).
  bool m_restsSharp = false;
  bool m_showSharp = false;
  // The same image blurred much more: frosted glass under the panels (the preview has no compositor blur).
  SharedTextureCache::Lease m_glassLease;
  // One glass image per panel background, inserted just under it in the panel's own group.
  std::vector<std::pair<const RectNode*, ImageNode*>> m_glassNodes;
  struct PanelMotion {
    Node* group = nullptr;
    const RectNode* bg = nullptr;
    bool open = false;
    AnimationManager::Id anim = 0;
  };
  std::vector<PanelMotion> m_panelMotion;
  Timer m_clockTimer;
  std::function<void(bool)> m_openChanged;
  std::shared_ptr<char> m_alive = std::make_shared<char>();
};
