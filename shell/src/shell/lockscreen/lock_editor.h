#pragma once

#include "config/config_types.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "lockscreen/lockscreen_settings.h"
#include "render/animation/animation_manager.h"
#include "render/core/shared_texture_cache.h"
#include "render/scene/input_dispatcher.h"
#include "shell/auth/auth_backdrop.h"
#include "shell/auth/auth_column.h"
#include "shell/auth/clock_placer.h"
#include "shell/editor/clock_samples.h"
#include "shell/editor/editor_chrome.h"
#include "shell/editor/look_shelf.h"
#include "shell/editor/picture_shelf.h"
#include "shell/editor/text_tools.h"
#include "shell/editor/widget_style_panel.h"
#include "shell/lockscreen/lock_glass.h"
#include "shell/lockscreen/lock_cards.h"
#include "shell/lockscreen/lock_editor_free.h"
#include "shell/lockscreen/lock_editor_slots.h"
#include "shell/lockscreen/lock_widget_layout.h"
#include "shell/editor/widget_gallery.h"
#include "ui/dialogs/layer_popup_host.h"
#include "wallpaper/wallpaper_depth.h"
#include "wayland/glass_surface.h"
#include "wayland/layer_surface.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class ConfigService;
class DesktopWidgetFactory;
struct DesktopWidgetRuntimeServices;
class Label;
class LockScreen;
class Node;
class RectNode;
class RenderContext;
class SelectDropdownPopup;
class WallpaperNode;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;

// The lock screen side of the one editor (rulebook 9.15 "Editor"): a full-screen Overlay layer surface previews the
// lock screen while the session is unlocked, and a clear one above it holds the tools (editor::EditorChrome), whose
// glass is Andromeda's own over the preview. It edits a draft with undo; Done and a change to the desktop side write
// the draft to the config, Escape drops it. It never runs on the session-lock surface.
class LockEditor final : public editor::EditorListener {
public:
  LockEditor();
  ~LockEditor() override;

  LockEditor(const LockEditor&) = delete;
  LockEditor& operator=(const LockEditor&) = delete;

  void initialize(
      WaylandConnection& wayland, ConfigService* config, RenderContext* renderContext, SharedTextureCache* textureCache,
      LockScreen* lockScreen, const DesktopWidgetRuntimeServices& widgetServices
  );
  // Opens on the output under the pointer. No-op while open. `tab`: from the desktop side, whose tools stand where these
  // come: what is open there opens here.
  void open(std::optional<editor::Tab> tab = std::nullopt, bool fromDesktop = false);
  // Drops the draft.
  void close();
  [[nodiscard]] bool isOpen() const noexcept { return m_surface != nullptr; }
  // Called with true once the editor's surfaces exist and with false when they close.
  void setOpenChangedCallback(std::function<void(bool)> callback) { m_openChanged = std::move(callback); }
  // Shows the desktop side with this tab; it is to close this side.
  void setDesktopCallback(std::function<void(std::optional<editor::Tab>)> callback) {
    m_showDesktop = std::move(callback);
  }
  // The first frame of both surfaces is on screen.
  void setShownCallback(std::function<void()> callback) { m_shown = std::move(callback); }
  // Called with the wallpaper whose depth the preview wants, or with an empty path when it wants none.
  void setDepthWallpaperCallback(std::function<void(const std::string&)> callback) {
    m_depthWallpaperChanged = std::move(callback);
  }
  // A depth mask may have been made for the previewed wallpaper.
  void onDepthMasksChanged();
  // Of a wallpaper's mask; none = there is nothing that could make one.
  void setDepthStatus(std::function<std::optional<WallpaperDepth::Status>(const std::string& picture)> status) {
    m_depthStatus = std::move(status);
  }
  // Where the on-screen keyboard is on an output: the tools stand beside it and the preview stays.
  void setKeyboardPlace(std::function<std::optional<InputRect>(wl_output*)> place) { m_keyboardPlace = std::move(place); }
  void onKeyboardMoved();

  // The editor's surface as the parent of a file dialog.
  [[nodiscard]] std::optional<LayerPopupParentContext> popupParentContextForSurface(Surface* surface) const;

  bool onPointerEvent(const PointerEvent& event);
  void onKeyboardEvent(const KeyboardEvent& event);

  // editor::EditorListener
  void showSide(editor::Side side) override;
  void undoStep() override;
  void redoStep() override;
  void finishEditing() override;
  void showTab(std::optional<editor::Tab> tab) override;
  void pickPicture(std::size_t index) override;
  void addPicture() override;
  void choosePictureFolder() override;
  void filterPictures(std::size_t filter) override;
  void switchPictureScope() override;
  void setBlur(float value) override;
  void setDim(float value) override;
  void pickLook(std::size_t index) override;
  void keepLook() override;
  void removeLook(std::size_t index) override;
  void pressLookChip(std::size_t index) override;
  void pickFont(std::size_t index, bool all) override;
  void showAllFonts(bool shown) override;
  void setClockSlider(editor::ClockSlider slider, float value) override;
  void setClockShape(float weight, float width) override;
  void pressClockToggle(std::size_t index) override;
  void pickMaterial(std::size_t index) override;
  void pickColour(std::size_t index) override;
  void chooseColour() override;
  void setWords(const std::string& words) override;
  void addText() override;
  void pickWidget(std::size_t index) override;
  void pressWidgetChip(std::size_t index) override;
  void filterWidgets(std::size_t filter) override;
  void searchWidgets(const std::string& text) override;
  void settled() override;

private:
  // Everything the editor changes; one step of undo is one of these.
  struct Draft {
    LockscreenConfig lock;
    bool hour24 = true;
    // The picture as picked: a file, "color:#rrggbb", or empty for the desktop's.
    std::string picture;
    bool allDisplays = true;
    std::vector<LockEditorFree::Item> placed;
    bool operator==(const Draft&) const = default;
  };
  enum class ClockToggle : std::uint8_t { Depth, AutoSize, AutoPlace, Stacked, Seconds, Hour24, Motion };

  [[nodiscard]] bool createSurfaces(const WaylandOutput& output);
  [[nodiscard]] Draft savedDraft() const;
  void prepareFrame(bool needsUpdate, bool needsLayout);
  void buildScene(float width, float height);
  void layoutScene(float width, float height);
  void applyWallpaper();
  void fadePicture();
  void showDim();
  // The lines that what is moved lies on.
  void showGuides(float scale);
  void layoutFrame(const AuthPlacement& place, float scale);
  void prepareTools();
  [[nodiscard]] editor::EditorTools tools() const;
  [[nodiscard]] editor::PictureTools pictureTools() const;
  [[nodiscard]] editor::LookTools lookTools() const;
  [[nodiscard]] editor::ClockTools clockTools() const;
  [[nodiscard]] editor::WidgetTools widgetTools() const;
  [[nodiscard]] std::vector<ClockToggle> clockToggles() const;
  [[nodiscard]] std::vector<editor::Swatch> colours() const;
  [[nodiscard]] const editor::LookShelf& looks() const;
  // The draft as a look.
  [[nodiscard]] editor::ScreenLook shownLook() const;
  // The file of the picture that shows, also where the draft names the desktop's.
  [[nodiscard]] std::string shownPicture() const;
  // The inks that Color accent and the picture give a clock.
  [[nodiscard]] Color accentInk() const;
  [[nodiscard]] Color pictureInk() const;

  // Notes the draft as it was for undo. Changes with the same `run` are one step until settled().
  void change(std::string_view run = {});
  void restore(Draft draft);
  // Pictures.
  [[nodiscard]] std::string pictureFolder() const;
  // Widgets.
  void loadSamples(const LockCards::Data& cards);
  [[nodiscard]] std::vector<LockEditorFree::Item> placedWidgets(const LockscreenWidgetsConfig& config) const;
  void addPlaced(const desktop_edit::Offer& offer);
  // How many kinds of the row under the clock stand before the gallery's offers.
  [[nodiscard]] std::size_t rowKinds() const;
  void removePlaced(int index);
  void nudgePlaced(int dx, int dy, bool big, bool resize);
  // The held widget follows the pointer, over the others.
  void dragPlaced(float x, float y);
  // Puts a widget over the others; its new place in the list.
  std::size_t raisePlaced(std::size_t index);
  // Where the digits of the clock are; empty: there is no clock.
  [[nodiscard]] AuthRect clockBlock() const;
  // What else is on the screen beside the widget at `index`, or beside the clock (none), to lie in line with.
  [[nodiscard]] std::vector<AuthRect> besides(std::optional<std::size_t> index) const;
  [[nodiscard]] lock_free::Field field(const std::vector<AuthRect>& others) const;
  [[nodiscard]] bool savePlaced();
  // Gives the widget the shape or the size with which it fills its box, by the rules of the desktop.
  void fitPlaced(LockEditorFree::Item& item);
  // The widget list as the row shows it: an empty list in Split = that layout's own row.
  [[nodiscard]] std::vector<std::string> shownWidgets() const;
  [[nodiscard]] AuthLayout layout() const;
  // The canvas: the clock, the places and the placed widgets under the tools.
  void canvasPointer(const PointerEvent& event);
  [[nodiscard]] bool toolsPointer(const PointerEvent& event);
  void stretchClock(float x, float y);
  // Moves the clock by that much from where it was as the move began; in a layout of its own it goes into the picture.
  void moveClock(float dx, float dy, bool snap);
  // While one of its controls is held the clock stays about the same middle, and no place is looked for. `pin`: it
  // stays there afterwards too.
  void holdClock(bool pin);
  void pinClock(float x, float middle);
  // The width that the automatic place chose becomes the user's own, so that the letters stay as they are.
  void keepClockLook();
  struct ClockHold {
    ClockSpot spot;
    // Of the digits on the screen, and half their height.
    float middle = 0.0F;
    float half = 0.0F;
    float dateHeight = 0.0F;
  };
  [[nodiscard]] ClockHold clockNow() const;
  // The clock of `hold` with its digits' middle at x, middle; `size` 0: as large as it was.
  [[nodiscard]] ClockSpot heldSpot(const ClockHold& hold, float size, float x, float middle) const;
  // Why nothing stands in front of the clock.
  [[nodiscard]] std::string depthNote() const;
  // The same for digits or letters of glass or of ink that can be cut; `answer`: what the cut came to.
  [[nodiscard]] std::string depthNoteOf(bool glass, bool cuts, ClockDepth::Answer answer) const;
  // The same for a placed clock or text; none for another widget and in a drag.
  [[nodiscard]] std::string depthNoteOf(const LockEditorFree::Item& item) const;

  // The user's own texts (lock_editor_text.cpp).
  [[nodiscard]] bool onText() const noexcept { return m_tab == editor::Tab::Text; }
  // The text the tools are for: the picked one, else the first; none is there: -1.
  [[nodiscard]] int textAt() const;
  // Its settings, or those of a new one.
  [[nodiscard]] editor::WidgetSettings textSettings() const;
  [[nodiscard]] editor::ClockTools textTools() const;
  // Changes that text, or makes one first.
  void dressText(const std::function<void(editor::WidgetSettings&)>& change, std::string_view run = {});
  bool makeText();
  // Moves a new text to where nothing else stands, if there is such a place.
  void clearText(LockEditorFree::Item& item) const;
  // Its box goes round it as its settings draw it, about the same middle.
  void fitText(LockEditorFree::Item& item);
  void stretchText(LockEditorFree::Item& item, float x, float y);
  // The settings of the picked widget (lock_editor_style.cpp). None: nothing is picked, or a tab is open.
  [[nodiscard]] LockEditorFree::Item* styledItem();
  void layoutStyle(Renderer& renderer);
  [[nodiscard]] bool styleCovers(float x, float y) const;
  void changeStyle(const std::string& key, WidgetSettingValue value);
  // False when the settings refused the draft: the user is told and the draft stays unsaved.
  [[nodiscard]] bool save();
  void refresh();
  void startClock();

  WaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  SharedTextureCache* m_textureCache = nullptr;
  LockScreen* m_lockScreen = nullptr;

  // The preview.
  std::unique_ptr<LayerSurface> m_surface;
  LockGlass m_clockGlass;
  ClockPlacer m_clockPlacer{WallpaperDepth::defaultCacheDir()};
  // The last path told to m_depthWallpaperChanged.
  std::string m_depthWallpaper;
  void reportDepthWallpaper(std::string path);
  std::function<void(const std::string&)> m_depthWallpaperChanged;
  std::function<std::optional<WallpaperDepth::Status>(const std::string& picture)> m_depthStatus;
  std::function<std::optional<InputRect>(wl_output*)> m_keyboardPlace;
  AnimationManager m_animations;
  std::unique_ptr<Node> m_root;
  Node* m_background = nullptr; // the picture and its dim, in m_root or in m_backdrop
  std::unique_ptr<AuthBackdrop> m_backdrop; // with m_root
  WallpaperNode* m_wallpaper = nullptr;
  RectNode* m_dim = nullptr;
  Label* m_themeNotice = nullptr;
  // Around the clock, with its corner to pull.
  RectNode* m_frame = nullptr;
  Node* m_handle = nullptr;
  // What the handle was drawn for; 0 = nothing yet.
  float m_handleScale = 0.0F;
  // The upright guide and the level one.
  std::array<RectNode*, 2> m_guides{};
  std::optional<float> m_guideX;
  std::optional<float> m_guideY;
  AuthRect m_frameRect;
  AuthRect m_handleRect;
  bool m_frameHover = false;
  AuthColumn m_auth;
  LockCards m_cards;
  LockEditorSlots m_slots;
  LockEditorSlots::State m_slotState;
  // Builds the live widgets of the placed boxes (the lock's own widget types and services).
  std::unique_ptr<DesktopWidgetFactory> m_widgetFactory;
  std::unique_ptr<WidgetGallery> m_gallery;
  // Keeps what it measured.
  mutable LockWidgetLayout m_widgetLayout;
  LockEditorFree m_free;
  LockEditorFree::State m_freeState;
  // The size of the text whose corner is held, as it was.
  float m_textBase = 0.0F;
  // A text that nothing was done to but writing it: its making and that are one step.
  std::string m_freshText;
  // The account column with a margin: what is new does not start there.
  AuthRect m_accountArea;

  // The tools. Destroyed in reverse order: the scene before its animations, the surface last of all.
  std::unique_ptr<LayerSurface> m_toolSurface;
  AnimationManager m_toolAnimations;
  std::unique_ptr<Node> m_toolRoot;
  InputDispatcher m_dispatcher;
  GlassSurface m_toolGlass;
  std::unique_ptr<SelectDropdownPopup> m_selects;
  std::unique_ptr<editor::EditorChrome> m_chrome;
  // Holds the panel, over the other tools.
  Node* m_styleGroup = nullptr;
  std::unique_ptr<WidgetStylePanel> m_style;
  bool m_styleLeft = false;
  // What the panel offers for the widget as it is: some read the time zone database.
  struct StyleSpecs {
    LockEditorFree::Item item;
    std::vector<settings::WidgetSettingSpec> specs;
  };
  std::optional<StyleSpecs> m_styleSpecs;
  std::vector<Node*> m_toolGrounds;
  Signal<>::ScopedConnection m_glassChanged;

  Draft m_draft;
  // As it was when this opened.
  Draft m_opened;
  // The settings refused the draft as it stands.
  bool m_saveRefused = false;
  std::vector<Draft> m_undo;
  std::vector<Draft> m_redo;
  std::string m_run;
  // Undo goes on after a look at the desktop side: the draft that was saved on leaving.
  std::optional<Draft> m_left;

  std::optional<editor::Tab> m_tab;
  bool m_allFonts = false;
  // The Looks tab shows the layouts.
  bool m_layouts = false;
  std::unique_ptr<editor::PictureShelf> m_shelf;
  // Reads the looks when they change.
  mutable editor::LookShelf m_looks;
  // What of the picture may stand in front of a clock, as the last layout had it.
  ClockBackdrop m_backdropShown;
  // One of each kind of row widget with this computer's own data: value, name.
  std::vector<std::pair<std::string, std::string>> m_samples;

  // Stretch handle drag: the pressed point and the clock size (logical px) at the press; the drag scales the size by
  // the pointer's distance from the clock's middle.
  bool m_stretchDrag = false;
  float m_stretchFrom = 0.0F;
  float m_stretchBase = 0.0F;
  // The clock size the last layout placed, in logical px.
  float m_clockPx = 0.0F;
  // The clock is pressed, and moved once the pointer went far enough: where from, and where it stood.
  struct ClockMove {
    float x = 0.0F;
    float y = 0.0F;
    bool moved = false;
  };
  std::optional<ClockMove> m_moveDrag;
  // The clock as the last layout placed it, and as it is moved: it stays there until its place is found.
  ClockSpot m_clockSpot;
  ClockHold m_moveFrom;
  float m_dateHeight = 0.0F;
  // The middle of its digits below ClockSpot::y.
  float m_clockMiddle = 0.0F;
  // Half of their width and height.
  std::pair<float, float> m_clockHalf;
  std::optional<ClockSpot> m_moved;
  std::optional<ClockHold> m_clockHold;
  // The weight and the axes that the last place was drawn with.
  std::pair<int, std::string> m_clockLook;
  // Where it was let go, for LockscreenConfig::clockPlace as it was saved then.
  std::optional<ClockSpot> m_handSpot;
  std::string m_handPlace;
  bool m_blurChanging = false;

  bool m_focusReported = false;
  Signal<wl_surface*, bool>::ScopedConnection m_focusConnection;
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
  ScreenLuma m_sharpLuma;
  // The picture that was there before, until the new one is read and has faded in over it.
  SharedTextureCache::Lease m_beforeLease;
  bool m_beforeSharp = false;
  float m_pictureFade = 1.0F;
  AnimationManager::Id m_pictureAnim = 0;
  // The dim as drawn: it glides to what the picture, the clock and the setting ask for. None before the first.
  std::optional<float> m_dimShown;
  // The first picture is there and fades in over the desktop.
  bool m_arrived = false;
  float m_dimWanted = 0.0F;
  AnimationManager::Id m_dimAnim = 0;
  // The lock rests sharp, and the preview shows it so (not while the Blur setting is being changed).
  bool m_restsSharp = false;
  bool m_showSharp = false;
  Timer m_clockTimer;
  std::function<void(bool)> m_openChanged;
  std::function<void(std::optional<editor::Tab>)> m_showDesktop;
  std::function<void()> m_shown;
  bool m_previewDrawn = false;
  bool m_toolsDrawn = false;
  std::shared_ptr<char> m_alive = std::make_shared<char>();
};
