#pragma once

#include "app/app_popover.h"
#include "app/pane_slide.h"
#include "app/sidebar_strip.h"
#include "core/deferred_close.h"
#include "core/shown_timer.h"
#include "ui/controls/context_menu.h"
#include "ui/palette.h"

#include "core/signal.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "platform/toplevel.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <utility>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace ui {
  struct AlertProps;
}

class AppLoop;
class Box;
class Button;
class ContextMenuPopup;
class CommandTable;
class Flex;
class Glyph;
class Image;
class Label;
class Renderer;
class ShaderSceneNode;
class Subsurface;
class StateStore;
struct KeyChord;
struct KeyboardEvent;
struct PinchEvent;
struct PointerEvent;
struct wl_surface;

// A first-party app window (docs/apps.md §2, rulebook §9.12): the compact app header with back / forward, title and
// window buttons, over the app's content. Size and maximized state persist in the app's StateStore under
// /window/<stateKey>/.
class AppWindow {
public:
  // Glass: the compositor blurs what lies below the whole window; the sidebar draws the Sheet tint over it and the main
  // pane the thick tint. Content that paints its own background must make it translucent to show the glass.
  // Glass: sidebar and content are glass over the blur; GlassSidebar and GlassContent make only that part glass.
  enum class Material : std::uint8_t { Solid, Glass, GlassSidebar, GlassContent };

  struct FirstSizeAxis {
    float fraction = 0.0F;
    std::uint32_t minimum = 0;
    std::uint32_t maximum = 0;
  };

  struct Config {
    std::string appId;
    std::string title;
    std::string tag; // names this window among its app's, for compositor window rules; empty: none
    std::string stateKey = "main";
    std::uint32_t width = 960; // logical px before ui scale, used when no state is saved
    std::uint32_t height = 640;
    std::uint32_t minWidth = 480;
    std::uint32_t minHeight = 320;
    // The window keeps width x height (min = max size, no saved size): compositors float it like a dialog.
    bool fixedSize = false;
    bool navigation = false; // back / forward buttons in the header (commands go.back, go.forward)
    float sidebarWidth = 0.0F; // logical px before ui scale; 0 = no sidebar
    Material material = Material::Solid;
    std::optional<float> glassAlpha; // tint alpha of the glass parts; nullopt: the desktop glass slider (Sheet)
    std::string parentWindow;  // portal form "wayland:<xdg-foreign handle>": a dialog of another app's window
    bool transparentContent = false; // the content area shows what lies below the window surface (a video subsurface)
    bool contentCard = false; // the content is a rounded card inset card_gap on the sidebar material
    bool headerWhenFullscreen = true;
    bool header = true; // false: a chromeless window (picture in picture); the content is the whole window
    bool moreMenu = false; // a More (…) circle before the window buttons: the commands by group (File, Edit, View, Go)
    // Set: the More menu starts with these commands (ids), and the groups are submenus under them.
    std::vector<std::string> moreTop;
    // The More circle leaves the header when the title needs its room.
    bool moreMenuYields = false;
    // A sidebar button that runs view.toggle-sidebar: before the caption title of a content card, else first in the header.
    bool sidebarToggle = false;
    bool sidebarResizable = false; // a drag on the sidebar's edge sets its width, a double click sets it back; saved
    // The content builder lays out for the width and height it gets: a size change rebuilds the scene, once an
    // interactive resize ends.
    bool contentFollowsSize = false;
    FirstSizeAxis firstWidth;
    FirstSizeAxis firstHeight;
    float narrowBelow = 760.0F;  // logical px of window: a narrower one keeps a strip of icons of its sidebar
    float stripInset = 0.0F;     // logical px: the whole sidebar's icons stand this much further in than the strip's
  };

  // Builds the content under the header; called on open, on requestRebuild(), when the scale changes and, with
  // Config::contentFollowsSize, when the window size changes.
  using ContentBuilder = std::function<std::unique_ptr<Node>(Renderer& renderer, float width, float height)>;
  // The full-height sidebar left of the header and content (rulebook §9.12, Settings-style opaque sidebar).
  using SidebarBuilder = std::function<std::unique_ptr<Node>(Renderer& renderer, float width, float height)>;

  AppWindow(AppLoop& loop, CommandTable& commands, StateStore& state, Config config);
  [[nodiscard]] CommandTable& commands() const noexcept { return m_commands; }
  // Sends the commands by group to the desktop's global menu bar when they or their enabled states changed. Runs on
  // open, on focus and after each key or click the window handled.
  void syncMenuBar();
  // Grows each time a window of this process gains focus; 0 for a window never focused.
  [[nodiscard]] std::uint64_t focusOrder() const noexcept { return m_focusOrder; }
  // When the window last gained focus; the epoch before that.
  [[nodiscard]] std::chrono::steady_clock::time_point focusedAt() const noexcept { return m_focusedAt; }
  ~AppWindow();

  AppWindow(const AppWindow&) = delete;
  AppWindow& operator=(const AppWindow&) = delete;

  bool open();
  void close();
  [[nodiscard]] bool isOpen() const noexcept { return m_surface != nullptr && m_surface->isRunning(); }
  // isOpen() stays true while a close guard decides; do not route a new launch to a retiring window.
  [[nodiscard]] bool acceptsLaunch() const noexcept {
    return isOpen() && !m_deferredClose.pending() && !m_surface->closePending();
  }

  void setContentBuilder(ContentBuilder builder) { m_builder = std::move(builder); }
  // Under Config::narrowBelow it is asked for a strip of icons, or for the whole sidebar at its own width, which opens
  // over the content from the strip. An icon stands at the same height in both, so a click aimed at it still lands.
  void setSidebarBuilder(SidebarBuilder builder) { m_sidebarBuilder = std::move(builder); }
  // For a sidebar that shows one of several sections: the strip shows their symbols and the section opens beside it, so the
  // builder makes no strip. `choose` puts a section in the sidebar.
  void setSidebarSections(std::function<SidebarSections()> sections, std::function<void(std::size_t)> choose) {
    m_sections = std::move(sections);
    m_chooseSection = std::move(choose);
  }
  // The sections, or the one in the sidebar, changed.
  void refreshSidebarStrip();
  // App controls in the header between the title and the window buttons (rulebook 9.12: view switch, search).
  void setHeaderAccessoryBuilder(std::function<std::unique_ptr<Node>()> builder) {
    m_headerAccessory = std::move(builder);
  }
  // floor: the accessory never folds below it; past it the title ellipsizes instead. keep: the accessory keeps this
  // while the title ellipsizes down to its minimum; above it the accessory only gets room the full title leaves.
  // line: the accessory's parts need this much in one piece; where the header or a pane's caption has less, the
  // accessory takes its own line under it, at full width.
  struct HeaderAccessoryWidths {
    float floor = 0.0F;
    float keep = 0.0F;
    float line = 0.0F;
  };
  // App controls between the sidebar button and the title (undo, redo); null: none now. rebuildHeaderAccessory() builds
  // them again too. The captions of a split (setContentCards) have none: there the app puts them in its accessory.
  void setHeaderLeadBuilder(std::function<std::unique_ptr<Node>()> builder) { m_headerLead = std::move(builder); }
  void setHeaderAccessoryWidths(std::function<HeaderAccessoryWidths(Renderer&)> widths) {
    m_headerAccessoryWidths = std::move(widths);
  }
  // The command palette over the content (Ctrl+Shift+P): every command of the table by name, with its keys. Opened again,
  // it closes. `closed` runs when it leaves with the keys, for the app to give them back to its content. The command that
  // opens it has the id kFindCommand, so it does not list itself.
  static constexpr std::string_view kFindCommand = "window.find-command";
  void openCommandPalette(std::function<void()> closed = {});
  void closeCommandPalette();
  // A sheet that lists every command with a shortcut, by group. `extra`: keys the app handles outside its command table.
  struct ShortcutRow {
    std::string group; // a menu section id
    std::string label;
    std::vector<std::string> keys; // keycap texts
  };
  void openShortcuts(std::vector<ShortcutRow> extra = {});
  [[nodiscard]] static std::vector<std::string> keycapTexts(const KeyChord& chord); // one per key
  // An app node in the title's place (the Files path), as wide as the room the accessory leaves; null: the title, for
  // as long as the window isn't built again. The window title stays
  // the surface's title. A press on an empty part of the slot goes to the title click and drag. With a slot,
  // HeaderAccessoryWidths::keep is the width the accessory takes when there is room, and floor its last button's.
  void setTitleSlotBuilder(std::function<std::unique_ptr<Node>()> builder) { m_titleSlotBuilder = std::move(builder); }
  // Builds only the slot again, in place. Not from inside one of its nodes' callbacks: defer it.
  void refreshTitleSlot();
  // A panel under the title slot, as wide as it, above the content (path suggestions); nullptr removes it. A window
  // rebuild drops it: the owner shows it again.
  // `under`: stands under this node instead, which has to stay as long as the panel.
  void setTitlePanel(std::unique_ptr<Node> panel, Node* under = nullptr);
  // The Solid main pane's plane, header included: the content's surface, so the header and the content read as one
  // plane. nullopt = solid_regular. Glass keeps its sheet tint.
  void setMainFill(std::optional<ColorSpec> fill);
  // A theme scene behind the whole window, with no blur. The sidebar and header take the text tint: the least surface
  // alpha at which label 2 keeps 4.5:1 over every sampled scene colour (rulebook 5.3). The main pane takes the light
  // `tint` when the content backs its own text (setSceneContentBacked), else the text tint.
  struct Scene {
    struct Shader {
      std::string source; // the fragment shader body (ShaderSceneNode contract)
      bool operator==(const Shader&) const = default;
    };
    struct Picture {
      std::string path; // an image file, drawn to cover the window; it never moves
      std::int64_t stamp = 0;
      bool operator==(const Picture&) const = default;
    };
    using Backdrop = std::variant<Shader, Picture>;
    Backdrop backdrop;
    Color surface;
    Color text;
    Color accent;
    std::vector<Color> inks; // text colours drawn over the scene: the text tint keeps 4.5:1 for each
    bool dark = false;
    float tint = 1.0F; // the surface's alpha over the scene where nothing needs it for contrast
    bool operator==(const Scene&) const = default;
  };
  // Called at every rebuild, so a scene follows a scheme change; nullopt shows no scene.
  void setSceneSource(std::function<std::optional<Scene>()> source);
  // Input, output or any change the user sees: the scene moves for scene_idle_ms after the last one, while the window is
  // active. Keys and pointer events in this window count already.
  void noteSceneActivity();
  // Reduced motion or battery saver: the scene stays on its current frame until this turns false.
  void setSceneHeld(bool held);
  // Reactions the scene reads as scene_busy, scene_success, scene_failure, scene_bell, scene_cwd, scene_host and
  // scene_remote; each wakes the scene.
  enum class ScenePulse : std::uint8_t { Success, Failure, Bell, Cwd, Host };
  void pulseScene(ScenePulse pulse);
  void setSceneBusy(bool busy);
  void setSceneSecret(bool secret); // a password prompt: the scene fades toward the surface
  void setSceneRemote(bool remote); // a shell on another host (SSH, container)
  // Screenshots, screencopy and screencasts show the window as black while true (a password prompt).
  void setCaptureSecure(bool secure);
  // Compositor shortcuts reach the window as plain keys while true (secure keyboard entry); the compositor's
  // window rules can still refuse.
  void setShortcutsInhibited(bool inhibited);
  // The content draws a backing under its own text (sceneTextBacking), so the main pane can stay light.
  void setSceneContentBacked(bool backed);
  // The surface alpha that, over the main pane's light tint, gives text the text tint; 0 without a scene.
  [[nodiscard]] float sceneTextBacking() const noexcept;
  [[nodiscard]] float headerHeight() const noexcept; // surface px
  [[nodiscard]] AnimationManager& animations() noexcept { return m_animations; }
  // Keys no command took and no text field owns (type-ahead, arrows in a list). True = handled.
  void setKeyHandler(std::function<bool(const KeyboardEvent&)> handler) { m_keyHandler = std::move(handler); }
  // Every key (press, repeat, release) before the window commands, when no menu, popover or sheet is open.
  // True = handled. A terminal uses it: its Ctrl and Alt chords belong to the program it runs.
  void setFirstKeyHandler(std::function<bool(const KeyboardEvent&)> handler) { m_firstKeyHandler = std::move(handler); }
  // A window-modal sheet (rulebook 9.10): a scrim over the window and the card centred on it. The builder runs on
  // each scene build; Escape, or a new sheet that replaces it, calls onCancel. Window keys and commands wait while it
  // shows.
  void presentSheet(std::function<std::unique_ptr<Node>(float scale)> builder, std::function<void()> onCancel) {
    presentSheetOf(SheetKind::Dialog, std::move(builder), std::move(onCancel));
  }
  // A 9.10 alert sheet (ui::alertCard); its default button has keyboard focus. Buttons dismiss it themselves.
  void presentAlert(const ui::AlertProps& alert, std::function<void()> onCancel);
  // The owner's next sheet in place of its own shown one: that one's onCancel does not run, as its question goes on.
  void replaceSheet(std::function<std::unique_ptr<Node>(float scale)> builder, std::function<void()> onCancel) {
    m_sheetCancel = {};
    presentSheet(std::move(builder), std::move(onCancel));
  }
  void replaceAlert(const ui::AlertProps& alert, std::function<void()> onCancel) {
    m_sheetCancel = {};
    presentAlert(alert, std::move(onCancel));
  }
  void dismissSheet();
  // Slides the sidebar out or back on spring.page (the Files Gallery is full-bleed). The window lays out once, for the
  // state the slide ends at; the sidebar and the pane then move over that layout, and the window buttons stay in place.
  void setSidebarVisible(bool visible);
  // Keep the sidebar out of content layout; reveal from the window edge or pin using the normal toggle.
  void setSidebarFloating(bool floating);
  // Shows or hides the sidebar, or a narrow window's strip, beside the content; nothing covers the content.
  void setSidebarDocked(bool docked);
  [[nodiscard]] bool sidebarDocked() const noexcept { return m_sidebarVisible; }
  // The whole sidebar lies over the content when it shows: in a narrow window, or when it floats.
  [[nodiscard]] bool sidebarOverlays() const noexcept { return m_sidebarFloating || m_compact; }
  // Closes a sidebar that lies over the content. False when there is none.
  bool closeSidebarOverlay();
  // Something in the sidebar was chosen: one that lies over the content in a narrow window goes, unless the pointer is on it.
  void sidebarChosen();
  // Shows the whole sidebar, for its search field.
  void revealSidebar();
  // A drag over the window, in scene coordinates: the strip opens under it as under the pointer. nullopt: it left.
  void dragOverSidebar(std::optional<std::pair<float, float>> at);
  // Gives the keys to the content when a hiding sidebar had them.
  void setContentFocus(std::function<void()> focus) { m_contentFocus = std::move(focus); }
  // The user's show/hide: this one is saved and restored at the next start.
  void toggleSidebar();
  // The sidebar builds again in place; the content keeps its nodes.
  void rebuildSidebar();
  // The header accessory builds again in place (setHeaderAccessoryBuilder).
  void rebuildHeaderAccessory();
  [[nodiscard]] bool sidebarVisible() const noexcept {
    return sidebarOverlays() ? m_floatingSidebarShown : m_sidebarVisible;
  }
  // Runs before the layout that gives the content a new size (px): the window resized or its sidebar toggled. Content that
  // sizes its own parts sets them here, and that one layout places them.
  void setContentSizeCallback(std::function<void(float width, float height)> callback) { m_onContentSize = std::move(callback); }
  // While the sidebar slides, the content shows itself for a pane `shown` px wide or says how it moves with the pane;
  // `far` is the pane's width at the other end of the slide. Without one the content travels with the leading edge.
  void setContentSlide(std::function<PaneContent(float shown, float far)> slide) { m_contentSlide = std::move(slide); }
  // Asks for a new window size (logical px before ui scale). False when the compositor sizes the window: then the
  // size becomes the minimum, so the compositor grows it.
  bool requestSize(std::uint32_t width, std::uint32_t height);
  // Gives a floating window the shape of what it shows, `aspect` = width / height: the largest such size inside the size
  // the user gave it. That size stays the remembered one, and returnSize() goes back to it. False, and nothing changes,
  // while the window is maximized, fullscreen, or sized by the user since or by the compositor.
  bool borrowShape(float aspect);
  void returnSize();
  // Saves the current geometry under the old key, then remembers size and state under this one.
  void setStateKey(std::string stateKey);
  // Config::contentFollowsSize, for an owner that sets the content builder after the window was added.
  void setContentFollowsSize(bool follows) noexcept { m_config.contentFollowsSize = follows; }
  [[nodiscard]] bool hasSheet() const noexcept { return static_cast<bool>(m_sheetBuilder); }
  // Expires when this window is destroyed; deferred work for this window passes it to callLaterIfAlive.
  [[nodiscard]] std::weak_ptr<const void> aliveToken() const noexcept { return m_alive; }
  void setClosedCallback(std::function<void()> callback) { m_onClosed = std::move(callback); }
  void setCloseRequestedCallback(std::function<void()> cb) { m_onCloseRequested = std::move(cb); }
  void noteCloseRequested();
  [[nodiscard]] bool closeRequested() const noexcept { return m_closeRequested; }
  void setParentLostCallback(std::function<void()> callback) { m_onParentLost = std::move(callback); }
  // Runs before a close from the header, Ctrl+W or the compositor; false keeps the window open, and the app later
  // closes it with finishClose (for example after it asks to save).
  void setCloseGuard(std::function<bool()> guard) { m_closeGuard = std::move(guard); }
  [[nodiscard]] bool closeAllowed() const { return !m_closeGuard || m_closeGuard(); }
  // Closes the window past its guard and tells the app, as a compositor close does.
  void finishClose();
  void deferClose(std::function<void()> callback) { m_deferredClose.post(m_alive, std::move(callback)); }
  // Runs when the compositor activates or deactivates the window (xdg_toplevel activated state).
  void setActiveCallback(std::function<void(bool active)> callback) { m_onActive = std::move(callback); }
  // A text field's owner pastes more than text: whether the field's menu offers Paste with no text to paste.
  void setPasteElse(std::function<bool(const Input&)> offers) { m_pasteElse = std::move(offers); }
  void setTitle(std::string title);
  // Where the title starts, unscaled px from the window's left edge, while nothing stands before it in the header.
  // Set before the first build.
  void setTitleInset(float inset) { m_titleInset = inset; }
  // contentCard: the caption's status symbol and state footnote beside the title; empty parts hide.
  struct Caption {
    std::string symbol;
    std::string state;
    bool danger = false; // a failure: symbol and state in Danger
    bool spinning = false; // a spinner replaces the symbol: work runs
    bool operator==(const Caption&) const = default;
  };
  void setCaption(Caption caption);
  // contentCard: a menu button ends the caption; it calls `open` with the scene point below it. Set before the first build.
  void setCaptionMenu(std::function<void(float sceneX, float sceneY)> open) { m_captionMenu = std::move(open); }
  // contentCard: the content draws its own cards (a split view), so the window draws no main card and no header. The
  // content puts buildSidebarToggle(), buildWindowButtons() and buildHeaderAccessory() in its captions. Rebuilds the window.
  void setContentCards(bool on);
  [[nodiscard]] bool contentCards() const noexcept { return m_contentCards; }
  // contentCard: a toolbar as wide as the window. The header leaves the card for a band over the sidebar and the card, at
  // the place it has in the card, with `lead` beside it over the sidebar's width and `tools` under both; `foot` stands at
  // the window's lower edge. Each is as high as it measures. nullopt: no band. Rebuilds the window.
  struct Bars {
    std::function<std::unique_ptr<Node>(float width, float height)> lead;
    std::function<std::unique_ptr<Node>(Renderer& renderer, float width)> tools;
    std::function<std::unique_ptr<Node>(Renderer& renderer, float width)> foot;
  };
  void setBars(std::optional<Bars> bars);
  [[nodiscard]] bool hasBars() const noexcept { return m_bars.has_value(); }
  // They are in the scene, or in the one that is being built: not in full screen, nor beside a split.
  [[nodiscard]] bool barsShown() const noexcept { return m_headNode != nullptr; }
  // Builds all three again in place. Not from inside one of their callbacks: defer it.
  void rebuildBars();
  // From the window's top edge to the content, in px.
  [[nodiscard]] float contentTop() const noexcept;
  [[nodiscard]] float cardRadius() const noexcept;
  [[nodiscard]] std::unique_ptr<Node> buildWindowButtons();
  // The sidebar button (config sidebarToggle); nullptr when the window has none.
  [[nodiscard]] std::unique_ptr<Node> buildSidebarToggle();
  [[nodiscard]] std::unique_ptr<Node> buildHeaderAccessory() { return m_headerAccessory ? m_headerAccessory() : nullptr; }
  [[nodiscard]] HeaderAccessoryWidths headerAccessoryWidths(Renderer& renderer) const {
    return m_headerAccessoryWidths ? m_headerAccessoryWidths(renderer) : HeaderAccessoryWidths{};
  }
  // The "more" button of a header or a caption: three small points in a round button. `open` gets the scene point
  // below it.
  [[nodiscard]] std::unique_ptr<Button> buildMoreButton(std::string tooltip,
                                                        std::function<void(float sceneX, float sceneY)> open);
  // A verified update waits: the header (and the top-right split caption) shows Restart to Update; onRestart runs on
  // click. Rebuilds the window.
  void setUpdateReady(std::string version, std::function<void()> onRestart);
  // The Restart to Update button, or its 24 px icon-only fold; nullptr while no update waits.
  [[nodiscard]] std::unique_ptr<Node> buildUpdateButton(bool folded);
  // An interactive move from a pointer press with this serial.
  void beginMove(std::uint32_t serial);
  // The edit menu of a text field in this window; false when the field is not in it.
  bool openTextMenu(class Input& input, float sceneX, float sceneY);
  // The keys held right now (KeyMod), for a drag that Shift keeps even.
  [[nodiscard]] std::uint32_t keyboardModifiers() const noexcept;
  // A click on the header title (Files: type a location, as Dolphin's editable path). Applies from the next rebuild.
  void setTitleClick(std::function<void()> click) { m_titleClick = std::move(click); }
  // Search mode (Files): the header hides back / forward, the title and More; the accessory takes the row.
  void setHeaderSearchMode(bool on);
  void requestRebuild();
  // Updates the back / forward buttons from their commands without a rebuild.
  void refreshNavigation();
  // Repaints or relayouts after a node changed in place.
  void invalidate();
  // Runs change with the GL context current (texture uploads outside a frame), then repaints what it changed.
  void updateInPlace(const std::function<void(Renderer&)>& change);
  // Raises the window for a launch that carried an xdg-activation token.
  void activate(const std::string& token);
  // A node over everything that follows the pointer (a dragged item's ghost); input passes through it. A rebuild drops
  // it, and a rebuild waits while a button is down.
  void setDragGhost(std::unique_ptr<Node> ghost);
  // The ghost's top-left at a scene point.
  void moveDragGhost(float sceneX, float sceneY);
  void clearDragGhost();
  // A context menu at a point in window (scene) coordinates; `activated` gets the entry id, after the menu closed.
  // Pointer and PopupButton: the menu's top-left at the point (a pop-up button passes its bottom-left).
  // Button: the menu centred below the point. Above: centred over it (a bar at the bottom of the window).
  enum class ContextMenuOrigin : std::uint8_t { Pointer, Button, PopupButton, Above };
  void openContextMenu(std::vector<ContextMenuControlEntry> entries, float sceneX, float sceneY,
                       std::function<void(std::int32_t id)> activated, ContextMenuOrigin origin = ContextMenuOrigin::Pointer);
  [[nodiscard]] bool contextMenuOpen() const noexcept;
  // A popover at `side` of `anchor` (a node of this window), `width` x `height` logical px before ui scale.
  // `sourceOpen` shows the open state on the control that opened it (rulebook 7, source hand-off): true once the
  // popover is open, false when it closes.
  using SourceOpen = std::function<void(bool open)>;
  void openPopover(const Node* anchor, float width, float height, std::function<std::unique_ptr<Node>(float scale)> content,
                   AppPopover::Side side = AppPopover::Side::Below, SourceOpen sourceOpen = {});
  // The same against a box in scene coordinates (part of a node, such as a bar without its padding).
  void openPopover(LayoutRect anchor, float width, float height, std::function<std::unique_ptr<Node>(float scale)> content,
                   AppPopover::Side side = AppPopover::Side::Below, SourceOpen sourceOpen = {});
  void refreshPopover();
  // The open popover takes a new anchor and size in place (same grab), then builds its content again; `content` says
  // whether that content is the same at another size or another page.
  void resizePopover(const Node* anchor, float width, float height,
                     AppPopover::Content content = AppPopover::Content::Same);
  void resizePopover(LayoutRect anchor, float width, float height,
                     AppPopover::Content content = AppPopover::Content::Same);
  void invalidatePopover(); // its nodes changed in place: relayout and repaint, no rebuild
  void closePopover();
  [[nodiscard]] bool popoverOpen() const noexcept;
  void toggleMaximized();
  void toggleFullscreen();
  [[nodiscard]] bool fullscreen() const noexcept;
  // An interactive resize moves the content size: content that depends on its width waits for the layout after it ends.
  [[nodiscard]] bool contentSizeMoving() const noexcept;
  // The content area on screen in surface coordinates (logical px); it moves while the sidebar slides.
  using Rect = LayoutRect;
  [[nodiscard]] Rect contentRect() const noexcept { return m_contentRect; }
  // The content's size in the layout (px): contentRect()'s once no slide runs.
  [[nodiscard]] std::pair<float, float> contentSize() const noexcept { return m_contentSize; }
  // Without the shadow around it, in px.
  [[nodiscard]] float windowWidth() const noexcept;
  // After each layout (size, scale or fullscreen change).
  void setLayoutCallback(std::function<void()> callback) { m_onLayout = std::move(callback); }

  [[nodiscard]] wl_surface* wlSurface() const noexcept;
  // A token another window or app activates with, naming the app it is for when `appId` is set; "" while the window has
  // no surface.
  [[nodiscard]] std::string activationToken(const std::string& appId = {});
  // ready gets the handle another client parents a window to (portal form); "" when closed or not supported.
  void exportHandle(std::function<void(const std::string& handle)> ready);
  [[nodiscard]] Material material() const noexcept { return m_config.material; }
  void setMaterial(Material material);
  void setGlassAlpha(std::optional<float> alpha);
  // This window's surface or its open menu popup: the app routes that surface's events here.
  [[nodiscard]] bool ownsSurface(const Surface* surface) const noexcept;
  [[nodiscard]] float uiScale() const noexcept { return m_uiScale; }
  // The desktop's ui scale: a fixed-size window takes its new size at once, another its new minimum; the caller rebuilds
  // after a change.
  void setUiScale(float scale);
  // Device px per logical px of the screen it is on; 1 before it shows. A picture drawn for the scene needs that many.
  [[nodiscard]] float pixelScale() const;
  [[nodiscard]] InputDispatcher& input() noexcept { return m_input; }
  [[nodiscard]] Toplevel* surface() noexcept { return m_surface.get(); }
  // Content ticks (clocks, elapsed times) start through ShownTimer on this, so they stop while the window is not shown.
  [[nodiscard]] ShownTimers& shownTimers() noexcept { return m_shownTimers; }

  // The app routes events here only for this window's surface (DeskApp::routePointer, routeKey).
  void onPointerEvent(const PointerEvent& event);
  void onPinchEvent(const PinchEvent& event);
  void onAxisStop();
  void onKeyboardEvent(const KeyboardEvent& event);

  // Builds the scene before the loop runs, while EGL loads: the build needs no GL.
  void prepareFirstFrame() { prepareFrame(true); }

private:
  [[nodiscard]] std::uint32_t scaled(std::uint32_t logical) const noexcept;
  void dispatchPointerEvent(const PointerEvent& event);
  void attachSheet(Renderer& renderer, float width, float height, float margin);
  void detachSheet();
  void prepareFrame(bool needsLayout);
  void buildScene(Renderer& renderer, float width, float height);
  [[nodiscard]] std::unique_ptr<Flex> buildHeader();
  [[nodiscard]] std::unique_ptr<Node> takeHeaderAccessory(Flex& row); // built for this header row
  void fillHeaderLead(Flex& row); // a HeaderRow
  // `swap` puts a new part into the scene and returns the old one: focus moves to the control with the same key, and
  // the next layout finds what is under the pointer.
  void swapPart(const std::function<std::unique_ptr<Node>()>& swap);
  bool m_hoverStale = false;
  void updateHeaderInset(float sidebarWidth);
  // The header accessory takes its own line under the header where the header, `width` px wide, cannot hold
  // HeaderAccessoryWidths::line. Returns how much the line's height changed.
  float fitHeaderLine(Renderer& renderer, float width);
  void saveGeometry();
  struct Size {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool operator==(const Size&) const = default;
  };
  Size m_minimum; // logical px before ui scale
  struct BorrowedSize {
    Size own;   // the user's
    Size shown; // the shape of the content
  };
  std::optional<BorrowedSize> m_borrowed;
  bool m_sizeDue = false; // returnSize() waits for the window to float again
  // xdg_toplevel resize edges under the pointer, 0 outside the band or while maximized.
  [[nodiscard]] std::uint32_t resizeEdgesAt(float x, float y) const;
  void onClosedByCompositor();
  [[nodiscard]] std::string key(const char* field) const;
  void openMoreMenu();
  void applyHeaderSearchMode();
  // Searching with the accessory in the header: the title and the other controls make room for it.
  [[nodiscard]] bool searchTakesHeader() const noexcept { return m_headerSearch && m_headerLineHeight <= 0.0F; }
  void wireTitleArea(InputArea& area); // the title click, and a drag that moves the window

  AppLoop& m_loop;
  CommandTable& m_commands;
  StateStore& m_state;
  Config m_config;
  ContentBuilder m_builder;
  SidebarBuilder m_sidebarBuilder;
  std::function<SidebarSections()> m_sections;
  std::function<void(std::size_t)> m_chooseSection;
  std::function<std::unique_ptr<Node>()> m_headerAccessory;
  std::function<std::unique_ptr<Node>()> m_headerLead;
  std::optional<std::string> m_updateVersion; // the verified update that waits for Restart
  Node* m_updateButtons[2] = {nullptr, nullptr}; // the header's labelled button and its fold
  std::function<void()> m_onUpdateRestart;
  std::function<HeaderAccessoryWidths(Renderer&)> m_headerAccessoryWidths;
  std::function<std::unique_ptr<Node>()> m_titleSlotBuilder;
  std::function<bool(const KeyboardEvent&)> m_keyHandler;
  std::function<bool(const KeyboardEvent&)> m_firstKeyHandler;
  std::function<void(bool)> m_onActive;
  std::function<bool(const Input&)> m_pasteElse;
  enum class SheetKind : std::uint8_t { Dialog, Alert }; // Dialog: the window wraps the builder's node in its card
  void presentSheetOf(SheetKind kind, std::function<std::unique_ptr<Node>(float)> builder, std::function<void()> onCancel);
  SheetKind m_sheetKind = SheetKind::Dialog;
  Button* m_sheetDefault = nullptr; // set by the alert builder in attachSheet, taken by focusSheetDefault
  void focusSheetDefault();
  std::function<std::unique_ptr<Node>(float)> m_sheetBuilder;
  std::function<void()> m_sheetCancel;
  // Builders of sheets dismissed or replaced while their card is still in the scene: a builder owns what its card's
  // nodes call into and write through, so it goes only once that card has left.
  std::vector<std::function<std::unique_ptr<Node>(float)>> m_sheetsLeaving;
  Node* m_sheetCard = nullptr;
  Node* m_overlay = nullptr; // the last root child: holds the drag ghost
  Node* m_ghost = nullptr;
  Node* m_sheetShade = nullptr;
  class InputArea* m_sheetScrim = nullptr;
  bool m_sheetHandoff = false; // dismissed this turn: a sheet presented now replaces it in place, without a new fade
  float m_sheetMix = 1.0F; // open motion: card opacity, scale 0.96 -> 1 (M31)
  std::uint32_t m_sheetAnim = 0;
  void setSheetMix(float mix);
  // Opens or closes from the place and speed on screen; one handle carries both ways.
  void driveSheet(bool shown, std::function<void()> settled);
  std::function<void()> m_onClosed;
  DeferredClose m_deferredClose;
  std::function<void()> m_onParentLost;
  std::function<void()> m_onCloseRequested;
  bool m_closeRequested = false;
  std::function<bool()> m_closeGuard;
  std::function<void()> m_onLayout;
  std::function<void(float, float)> m_onContentSize;
  std::function<PaneContent(float, float)> m_contentSlide;
  std::pair<float, float> m_contentSize{};
  bool m_layoutAhead = false; // changes made now are in the layout of this frame
  bool m_sheetAttach = false; // a sheet waits to join the scene without a rebuild
  bool m_sheetDetach = false; // a closed sheet waits to leave it
  Rect m_contentRect;
  float m_uiScale = 1.0F;

  std::unique_ptr<Toplevel> m_surface;
  std::unique_ptr<Node> m_root;
  Label* m_titleLabel = nullptr;
  Glyph* m_captionSymbol = nullptr;
  class Spinner* m_captionSpinner = nullptr;
  Label* m_captionState = nullptr;
  Caption m_caption;
  std::function<void(float, float)> m_captionMenu;
  void applyCaption();
  std::function<void()> m_titleClick;
  bool m_compact = false; // a narrow window whose sidebar builder makes the strip
  void swapSidebar(Renderer& renderer, float height);
  Node* m_titleRow = nullptr;
  Button* m_sidebarButton = nullptr;
  std::shared_ptr<class CommandPalette> m_palette; // open; shared, as the close motion outlives it here
  Node* m_paletteLayer = nullptr;                  // in m_root
  std::function<void()> m_paletteClosed;
  void attachCommandPalette(Renderer& renderer);
  Node* m_titleSlotArea = nullptr; // in m_titleRow, with a slot builder
  Node* m_titleSlot = nullptr;     // in m_titleSlotArea
  Node* m_panelUnder = nullptr;    // the title panel stands under it
  Node* m_panelLayer = nullptr; // over the content: the title panel
  bool m_headerSearch = false;
  bool m_contentCards = false;
  bool m_buildingHeader = false;
  Button* m_maximizeButton = nullptr;
  std::array<Button*, 2> m_navButtons{};
  Button* m_moreButton = nullptr;
  void updateFloatingSidebar(bool timerFired = false);
  [[nodiscard]] float floatingSidebarTop() const noexcept;
  [[nodiscard]] float floatingSidebarHeight(float bodyHeight) const noexcept;
  void showFloatingSidebar(bool shown);
  void placeFloatingSidebar(float height, float margin);
  [[nodiscard]] bool focusInside(const Node* subtree) const noexcept;
  [[nodiscard]] bool focusInFloatingSidebar() const noexcept;
  void attachFloatingSidebar(Renderer& renderer, float height, float margin);
  std::unique_ptr<Flex> buildSidebarList(Renderer& renderer, float width, float height);
  // The window is narrow and keeps a strip of its sidebar.
  [[nodiscard]] bool stripped() const noexcept { return m_compact || (m_sidebarFloating && m_sections != nullptr); }
  // The whole sidebar stands over the strip that it takes the place of.
  [[nodiscard]] bool unfolded() const noexcept { return m_compact && (m_floatingSidebarShown || m_panelMix > 0.0F); }
  void foldSidebar(); // at once, before the scene changes
  struct SidebarSpot {
    bool strip = false;
    bool panel = false; // on what shows of the whole sidebar
    bool edge = false;  // where a sidebar without a strip comes from
  };
  [[nodiscard]] SidebarSpot sidebarSpot(float x, float y) const;
  void pressBesideSidebar(const PointerEvent& event);
  void chooseSection(std::size_t section);
  InputArea* m_floatingSidebar = nullptr;
  // Inside it: the slot, which clips a card that slides, the card's shadow, and the card with what it holds.
  Node* m_floatingSlot = nullptr;
  Box* m_floatingShade = nullptr;
  Node* m_floatingView = nullptr;
  Box* m_floatingCard = nullptr;
  float m_floatingSidebarBuildHeight = 0.0F;
  Flex* m_dockNode = nullptr;    // beside the content: the sidebar, or the strip
  Flex* m_sidebarNode = nullptr; // holds what the builder made: m_dockNode, or in m_floatingSidebar
  Flex* m_sidebarList = nullptr;
  SidebarStrip* m_strip = nullptr;
  std::optional<std::size_t> m_sectionDue; // the pointer rests on its symbol
  Timer m_sectionTimer;
  InputArea* m_sidebarGrip = nullptr; // over the sidebar's edge (config sidebarResizable)
  float m_sidebarWide = 0.0F;         // the full sidebar's width in logical px
  void buildSidebarGrip();
  void setSidebarWidth(float width);
  Flex* m_bodyNode = nullptr;
  Flex* m_stageNode = nullptr; // in m_root: the head, m_bodyNode and the foot
  std::optional<Bars> m_bars;
  Flex* m_headNode = nullptr;  // over the sidebar and the card; null without m_bars, as the next ones
  Flex* m_headPlane = nullptr; // in m_headNode
  Flex* m_leadNode = nullptr;
  Flex* m_toolsNode = nullptr; // holds what `tools` and `foot` made
  Flex* m_footNode = nullptr;
  std::array<Node*, 3> m_barParts{}; // what the builders of the lead, the tools and the foot made
  float m_toolsHeight = 0.0F;
  float m_footHeight = 0.0F;
  [[nodiscard]] float headHeight() const noexcept;
  // What the sidebar and the card have of a window so high.
  [[nodiscard]] float bodyHeight(float height) const noexcept { return std::max(0.0F, height - headHeight() - m_footHeight); }
  [[nodiscard]] float cardFoot() const noexcept { return m_footHeight > 0.0F ? 0.0F : m_cardGap; }
  void fillBars(Renderer& renderer, float width);
  void fillLead();
  [[nodiscard]] std::optional<PaletteTone> chromeTone() const;
  [[nodiscard]] ColorSpec sidebarGlass(const ColorSpec& glassFill) const;
  [[nodiscard]] bool glassSidebar() const noexcept;
  [[nodiscard]] bool glassContent() const noexcept;
  Flex* m_mainNode = nullptr;
  std::optional<ColorSpec> m_mainFill;
  void applyScene(std::optional<Scene> scene);
  std::optional<Scene> m_scene;
  std::function<std::optional<Scene>()> m_sceneSource;
  ShaderSceneNode* m_sceneNode = nullptr; // null for a Picture backdrop
  Image* m_scenePicture = nullptr;
  float m_sceneSeconds = 0.0F;
  std::optional<Scene> m_sceneMeasured; // the scene the tints below were measured for
  float m_sceneTextTint = 1.0F;
  bool m_sceneContentBacked = false;
  Flex* m_headerNode = nullptr;
  Flex* m_headerLine = nullptr; // under the header, for an accessory the header cannot hold
  float m_headerLineHeight = 0.0F;
  float m_nativeControlsInset = 0.0F;
  float m_titleInset = 0.0F;
  Flex* m_cardFrame = nullptr; // the plane under a content card, null without one
  void measureScene();
  void applySceneFills();
  void applyMainFill();
  std::chrono::steady_clock::time_point m_sceneStepped{}; // when the scene clock last advanced
  std::chrono::steady_clock::time_point m_sceneAwakeUntil{};
  bool m_activated = false;
  Signal<bool> m_activeChanged; // for window buttons that dim with the window
  bool m_sceneHeld = false;
  bool m_sceneBusy = false;
  bool m_sceneSecret = false;
  bool m_sceneRemote = false;
  bool m_captureSecure = false;
  float m_sceneBusyLevel = 0.0F;
  float m_sceneSecretLevel = 0.0F;
  float m_sceneRemoteLevel = 0.0F;
  std::array<std::optional<std::chrono::steady_clock::time_point>, 5> m_scenePulses{}; // by ScenePulse
  bool m_sceneTicking = false; // a scene step waits on its present or the step timer
  Timer m_sceneTimer;
  Timer m_sizeTimer;
  ShownTimers m_shownTimers;
  // The scene draws on its own subsurface below the window at reduced resolution: its frames repaint only that layer,
  // and the window's own frames stay as cheap as without a scene.
  std::unique_ptr<Subsurface> m_sceneLayer;
  struct SceneGeometry {
    float width = 0.0F, height = 0.0F, margin = 0.0F, radius = 0.0F;
    bool operator==(const SceneGeometry&) const = default;
  };
  SceneGeometry m_sceneGeometry;
  bool m_sceneAwaitsParent = false;
  bool m_scenePictureLoadAttempted = false;
  std::unique_ptr<Node> m_sceneRoot;
  Box* m_sceneBase = nullptr;
  Node* m_sceneClip = nullptr;
  bool prepareSceneLayerForPresent(); // true: the window must commit this frame

  void syncSceneLayer(float width, float height, float margin, float radius);
  void sceneTick();
  void wakeScene();
  float m_sidebarMix = 1.0F; // how far the sidebar is out on screen: 0 = collapsed
  bool m_sidebarSliding = false; // the pane is drawn away from its layout
  // The main pane in the window body; gap: the card's inset at the sidebar's side.
  struct Pane {
    float x = 0.0F;
    float width = 0.0F;
    float gap = 0.0F;
  };
  [[nodiscard]] Pane pane(float bodyWidth, float sidebarMix) const noexcept;
  [[nodiscard]] float dockWidth() const noexcept; // of the sidebar or strip beside the content; 0 without one
  [[nodiscard]] float dockTop() const noexcept;
  [[nodiscard]] float dockBottom() const noexcept;
  void dockSidebar();
  void showSidebar();
  [[nodiscard]] float headerLeading(float sidebarWidth) const noexcept;
  Box* m_sidebarUnder = nullptr; // the sidebar tint under the pane's concave corners; null without them
  Flex* m_holderNode = nullptr;  // clips the content
  const Node* m_headerTrail = nullptr; // the first header child that keeps its place at the window's end
  Box* m_paneTail = nullptr;
  [[nodiscard]] float frameRadius() const noexcept;
  std::optional<int> m_frameRadius;
  float m_cardGap = 0.0F; // contentCard: the inset around the main pane, in surface px
  std::vector<InputRect> m_blur; // the blur region last sent; empty = none
  void syncBlur();
  bool m_sidebarVisible = true;
  bool m_sidebarFloating = false;
  bool m_floatingSidebarShown = false;
  bool m_floatingSidebarPinned = false;
  bool m_floatingSidebarSuppressReveal = false; // after manual dismissal, wait for the pointer to leave the edge
  std::optional<std::pair<float, float>> m_sidebarPointer;
  Timer m_floatingSidebarTimer;
  bool m_floatingSidebarPendingReveal = false;
  std::function<void()> m_contentFocus;
  std::uint32_t m_sidebarAnim = 0;
  float m_panelMix = 0.0F; // how far a sidebar over the content is out
  std::uint32_t m_panelAnim = 0;
  std::unique_ptr<ContextMenuPopup> m_menu;
  std::unique_ptr<class SelectDropdownPopup> m_select;
  std::unique_ptr<AppPopover> m_popover;
  SourceOpen m_popoverSource; // set while the popover is open
  AnimationManager m_animations;
  InputDispatcher m_input;
  bool m_rebuild = true;
  std::pair<float, float> m_builtSize{}; // window size of the last buildScene
  bool m_buttonDown = false;
  int m_buttonsHeld = 0;
  bool m_pointerInside = false;
  bool m_inResizeBand = false;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true); // deferred lambdas skip a destroyed window
  std::vector<MenuBarItem> m_menuBar; // as last sent
  std::uint64_t m_focusOrder = 0;
  std::chrono::steady_clock::time_point m_focusedAt;
};
