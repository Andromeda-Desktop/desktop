#pragma once
#include "bar/bar_settings.h"
#include "core/latest_request.h"
#include "config/config_types.h"
#include "design_tokens.h"
#include "platform/surface.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "shell/panel/attached_panel_context.h"
#include "shell/panel/panel_click_shield.h"
#include "shell/panel/panel_lifecycle.h"
#include "shell/panel/panel_slot.h"
#include "shell/panel/persistent_panel_host.h"
#include "ui/dialogs/layer_popup_host.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/glass_surface.h"
#include "wayland/hyprland/popup_grab_host.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

class ConfigService;
class CompositorPlatform;
class ContextMenuPopup;
struct ContextMenuControlEntry;
class SelectDropdownPopup;
class Box;
class IpcService;
class FocusGrab;
class LayerSurface;
class Node;
class Panel;
class RenderContext;
class Surface;
class WaylandConnection;
class WaylandSurface;
enum class LayerShellLayer : std::uint32_t;
enum class LayerShellKeyboard : std::uint32_t;
struct KeyboardEvent;
struct PointerEvent;
struct wl_output;
struct wl_surface;
struct wl_callback;

// Which point of the panel's width anchorX names: its centre, or its trailing edge (a sheet under the bar's end island).
enum class PanelAnchorAlign : std::uint8_t { Center, End };

// Which host a panel lives in: the one sheet slot, or a surface of its own (PersistentPanelHost).
enum class PanelHosting : std::uint8_t { Sheet, Persistent };

struct PanelOpenRequest {
  wl_output* output = nullptr;
  float anchorX = 0.0F;
  PanelAnchorAlign anchorAlign = PanelAnchorAlign::Center;
  float anchorY = 0.0F;
  bool hasExplicitAnchor = false;
  bool hasAnchorPosition = false;
  std::string_view context;
  std::string_view sourceBarName;
  // The bar island the panel opens from: its wl_surface and x, y, width, height in that surface. The panel grows out
  // of it when the compositor supports dsk_surface_v1.set_clip_from.
  wl_surface* sourceSurface = nullptr;
  std::array<float, 4> sourceRect{};
  // The same source as x, y, width, height on the output, for pieces that grow out of it (Panel::PourMotion::Grow).
  std::optional<std::array<float, 4>> sourceOutputRect;
  // The source sits in the bar's centre lane (see Panel::centersWithCenterLane).
  bool fromCenterLane = false;
  // A drag on the island that opens the panel: the sheet follows tracker positions 0..trackerRange instead of
  // animating. Bindings apply on the tracker surface's commit, so commitTracker asks its owner to commit.
  std::weak_ptr<DskTrackerClient> tracker;
  double trackerRange = 0.0;
  std::function<void()> commitTracker;
  // A deferred focus probe supplies placement only, never an invocation origin.
  wl_output* probedOutput = nullptr;
  // The user's own click or key press asked for this: an app window that is already open comes forward.
  bool userInput = false;
  // A token already minted from that input (see PanelManager::openWindowFromInput) for a caller whose open runs
  // after its source surface is gone. It replaces the request `userInput` would make.
  std::string activationToken;
};

// A page that grows out of one glass piece and returns into it (rulebook 7.4 Morph): the shape is one more piece, so
// the pieces around it stay on their places and cross with the page.
struct SheetHop {
  struct Frame {
    std::array<float, 4> shape; // where the shape is, scene x, y, width, height
    std::array<float, 4> page;  // the page's own rect at rest, which it is laid out at
    float grown = 0.0F;         // 0 = the piece, 1 = the sheet
    float travel = 0.0F;        // 0..1 since the hop last started or turned around
  };
  std::function<const Node*()> piece; // the piece the page belongs to; null once it is gone
  std::function<void(const Frame&)> frame;
  std::function<void(bool open)> ended;
};

// One panel surface and everything drawn on it. PanelManager has the panel in hand as its base; the retiring one is
// parked, and changes places with it only while one of its own callbacks runs (PanelManager::onSheet).
struct PanelSheet {
  std::uint32_t m_sheetId = 0;
  // Another panel opened during this one's close: it takes no input, and ends with its Return.
  bool m_retiring = false;
  RequestEpoch m_destroy; // invalidates stale deferred ends of a close

  std::unique_ptr<WaylandSurface> m_surface;
  // Morphs the detached panel from its bar island; null when the panel opens with the shell's own reveal.
  DskSurfaceClient* m_dsk = nullptr; // m_surface's own; null while unused
  std::vector<std::unique_ptr<DskShapeClient>> m_pieceShapes;
  std::vector<DskSurfaceClient::Value> m_pieceClips;
  std::vector<float> m_pieceOpacity;
  std::unordered_map<const Node*, DskSurfaceClient::Value> m_pieceRects; // unrounded, at the last frame
  bool m_piecesShown = false;
  enum class BodyGlass : std::uint8_t { None, Card, Clip };
  BodyGlass m_bodyGlass = BodyGlass::None; // of m_surface
  GlassCard m_bodyCard{};                  // Card: rect and corners, surface-local
  // The last body and clip rects applyPanelCompositorBlur took: body x, y, w, h, clip x, y, w, h.
  std::optional<std::array<int, 8>> m_bodyGlassInput;
  wl_surface* m_morphSource = nullptr;
  std::array<float, 4> m_morphSourceRect{};
  std::optional<std::array<float, 4>> m_growSourceOutput;
  // The panel surface's top left on the output: maps m_growSourceOutput into scene coordinates.
  std::array<float, 2> m_panelSurfaceOrigin{};
  // A poured or grown piece in motion: its rest scale and its progress v (1 = at rest). The motion moves the piece by its
  // translation, so layout keeps the rest position. It lives from the motion's start until an open settles, so a
  // reversal mid-way returns the piece home. `motion` drives v, `content` the piece's own opacity, which is its content's.
  struct PieceRest {
    float scaleX, scaleY, v;
    AnimationManager::Id motion = 0;
    AnimationManager::Id content = 0;
    bool contentWaits = false; // for the content gate
  };
  std::unordered_map<const Node*, PieceRest> m_pieceRest;
  float m_morphSourceRadius = 0.0F;
  std::weak_ptr<DskTrackerClient> m_gestureTracker;
  double m_gestureRange = 0.0;
  std::function<void()> m_commitTracker;
  bool m_morphSettled = false;
  struct ScaleFrom {
    double scale;
    DskSurfaceClient::Value shift;
  };
  // Set while the surface opened with the compositor scale motion: the transform its close returns to.
  std::optional<ScaleFrom> m_scaleFrom;
  bool m_morphClipRunning = false;
  bool m_cardClipRunning = false;
  // How the running close returns; a reopen turns the same motion around.
  enum class CloseMotion : std::uint8_t { Fade, Attached, Pieces, Morph, Scale };
  CloseMotion m_closeMotion = CloseMotion::Fade;
  AnimationManager::Id m_closeEnd = 0; // the shell spring that ends a pieces close
  AnimationManager::Id m_rootFade = 0;
  struct Hop {
    SheetHop face;
    std::array<float, 4> from{}; // the piece's rect
    float fromRadius = 0.0F;
    std::array<float, 4> shape{}; // on screen now
    float radius = 0.0F;
    // How far the shape was off its new path when the hop turned or its ends moved; the travel takes it to 0.
    std::array<float, 4> carry{};
    float grown = 0.0F;
    float turnedAt = 0.0F; // `grown` when the hop last started or turned around
    bool open = true;
    std::array<float, 4> page{}; // the page's rect, which the card has only while the hop opens
    bool measured = false;       // `page` is the page's own height; it stays until the hop lands
    bool turned = true;          // the next layout gives the hop its new path
    AnimationManager::Id motion = 0;
    bool landed = false; // it landed during a close: a reopen finishes it
  };
  std::optional<Hop> m_hop;
  DskSurfaceClient::Value m_morphClipTarget{};
  DskSurfaceClient::Value m_restClip{}; // the clip restSheetClip sent: the sheet rect, or zero (no clip)
  bool m_sheetElevated = false;         // Elevation E3 sent: the compositor draws the sheet shadow, not m_panelShadowNode
  bool m_morphExtend = false; // the sheet fill and blur extend into the margin while the island morph runs
  std::int32_t m_morphMarginX = 0;
  std::int32_t m_morphMarginY = 0;
  // Overshoot room above the sheet; only a sheet that grows upward from a bottom bar needs it.
  std::int32_t m_morphMarginUp = 0;
  // The side of the sheet that faces the bar it opened from.
  DskSurfaceClient::CoverEdge m_morphEdge = DskSurfaceClient::CoverEdge::Top;
  std::optional<float> m_islandBackgroundOpacity;
  GlassInk m_sheetInk;
  LayerSurface* m_layerSurface = nullptr;
  LayerShellLayer m_panelLayer = LayerShellLayer::Top;
  // Declared before the scene: ~Node() calls cancelForOwner().
  std::shared_ptr<AnimationManager> m_animations;
  std::unique_ptr<Node> m_sceneRoot;
  Node* m_bgNode = nullptr;
  Node* m_contentNode = nullptr;
  Node* m_detachedRevealClipNode = nullptr;
  Node* m_detachedRevealContentNode = nullptr;
  Node* m_attachedRevealClipNode = nullptr;
  Node* m_attachedRevealContentNode = nullptr;
  Box* m_panelShadowNode = nullptr;
  Box* m_panelContactShadowNode = nullptr;
  Box* m_dialogDim = nullptr;

  Panel* m_activePanel = nullptr;
  std::string m_activePanelId;
  std::string m_pendingOpenContext;

  wl_output* m_output = nullptr;
  wl_surface* m_wlSurface = nullptr;
  float m_contentWidth = 0.0F;
  float m_contentHeight = 0.0F;
  std::int32_t m_panelInsetX = 0;
  std::int32_t m_panelInsetY = 0;
  std::uint32_t m_panelVisualWidth = 0;
  std::uint32_t m_panelVisualHeight = 0;
  std::optional<InputRect> m_panelOutputInputRect;
  // Content-fitted panels (Panel::fitsContentHeight): the surface is sized once at open for
  // the panel's maximum height (the slot), and the visible card moves within it as the
  // content changes. The card keeps the slot edge the panel is anchored to: top-anchored
  // panels grow down, bottom-anchored ones up, centered ones both ways.
  // Island: the card top follows `desiredTopY` (screen y), clamped into the slot.
  enum class CardAlign : std::uint8_t { Start, Center, End, Island };
  struct ContentFit {
    bool enabled = false;
    CardAlign align = CardAlign::Start;
    std::int32_t slotInsetY = 0;
    std::uint32_t slotHeight = 0;
    std::int32_t slotOutputY = 0;
    std::int32_t desiredTopY = 0;
    std::optional<AttachedPanelGeometry> attachedSlotGeometry;
    // Height the content asked for; the card animates toward it. 0 until first measured.
    std::uint32_t targetHeight = 0;
    AnimationManager::Id animation = 0;
    AnimationManager::Id slide = 0; // of the content, whose top moves with the card's
  };
  ContentFit m_contentFit;
  struct ModeCardSlot {
    std::int32_t maxWidth = 0;
    std::int32_t maxHeight = 0;
    std::int32_t bleedLeft = 0;
    std::int32_t bleedTop = 0;
    float anchorX = 0.5F;
    float anchorY = 0.0F;
    InputRect slot{};
    InputRect current{};
    InputRect from{}; // the path `animation` runs, 0..1
    InputRect to{};
    std::int32_t preferredWidth = 0;
    std::int32_t preferredHeight = 0;
    std::int32_t targetWidth = 0;
    std::int32_t targetHeight = 0;
    AnimationManager::Id animation = 0;
  };
  std::optional<ModeCardSlot> m_modeCard;

  // Fill axes derive their visual size from the compositor-configured surface
  // size in buildScene; that math also needs the trailing shadow bleed.
  bool m_panelFillWidth = false;
  bool m_panelFillHeight = false;
  bool m_outgoingDragInputSuspended = false;
  std::int32_t m_detachedBleedRight = 0;
  std::int32_t m_detachedBleedBottom = 0;
  float m_attachedBackgroundOpacity = 1.0F;
  bool m_attachedContactShadow = false;
  float m_attachedRevealProgress = 1.0F;
  AnimationManager::Id m_attachedRevealAnimId = 0;
  bool m_slideRunning = false; // the attached surface has its reveal clip
  float m_detachedRevealProgress = 1.0F;
  AttachedRevealDirection m_attachedRevealDirection = AttachedRevealDirection::Down;
  AttachedRevealDirection m_detachedRevealDirection = AttachedRevealDirection::Down;
  // The opacity of all content (rulebook 7.4): 0 until the open spring has travelled 35 %, then on fade; out on fade_out.
  float m_contentGate = 1.0F;
  AnimationManager::Id m_contentFade = 0;
  bool m_contentWaits = false; // the gate has not been passed yet
  std::string m_attachedBarPosition; // "top" / "bottom" / "left" / "right" while attached, empty otherwise
  std::string m_sourceBarName;       // name of the bar that opened the current panel
  std::optional<AttachedPanelGeometry> m_attachedPanelGeometry;
  bool m_attachedToBar = false;
  bool m_attachedOpenAnimationPending = false;
  std::unique_ptr<SelectDropdownPopup> m_selectPopup;
  std::unique_ptr<ContextMenuPopup> m_panelMenu;
};

class PanelManager : public PopupGrabHost, private PanelSheet {
public:
  PanelManager();
  ~PanelManager() override;

  PanelManager(const PanelManager&) = delete;
  PanelManager& operator=(const PanelManager&) = delete;

  static PanelManager& instance();
  // An app launch from the open panel starts from `node` (dsk_surface_v1.launch_from); call it just before launching.
  void launchFrom(const Node& node) const;
  static PanelManager* current() noexcept;

  void initialize(CompositorPlatform& platform, ConfigService* config, RenderContext* renderContext);

  // Optional: invoked from shell UI (e.g. control center) to spawn the standalone settings toplevel. A non-empty
  // token is the user's click: an open Settings window comes forward with it.
  void setOpenSettingsWindowCallback(std::function<void(std::string context, std::string token)> callback);
  void setSettingsWindowOpenProbe(std::function<bool()> probe) { m_settingsWindowOpen = std::move(probe); }
  // Opens `panelId` in an app window instead of a panel surface; `toggle` closes an open window. A non-empty token
  // is the user's click: a window that is already open comes forward with it.
  void setWindowPanel(
      std::string panelId, std::function<void(bool toggle, wl_output* output, std::string token)> open,
      std::function<void()> close, std::function<bool()> isOpen
  ) {
    m_windowPanels[std::move(panelId)] =
        WindowPanel{.open = std::move(open), .close = std::move(close), .isOpen = std::move(isOpen)};
  }
  void setOpenWidgetSettingsCallback(std::function<void(std::string barName, std::string widgetName)> callback);
  // Returns false when the plugin is unknown, disabled, or exposes no settings.
  void setOpenPluginSettingsCallback(std::function<bool(std::string pluginId)> callback);
  void setCloseSettingsWindowCallback(std::function<void()> callback);
  void setToggleSettingsWindowCallback(std::function<void(std::string context, wl_output*, std::string token)> callback);
  void setCloseDesktopWidgetsEditorCallback(std::function<void()> callback);
  // `userInput` is the user's own click or key press: an open Settings window then comes forward, un-minimized and
  // on its workspace. Without it (IPC, plugins, services) an open window stays where it is.
  // A non-empty `activationToken` is one already minted from that input; it replaces the request `userInput` makes.
  void openSettingsWindow(std::string context = "", bool userInput = false, std::string activationToken = {});
  [[nodiscard]] bool settingsWindowOpen() const { return m_settingsWindowOpen && m_settingsWindowOpen(); }
  // True when `panelId` opens in an app window (Wallpaper) that is open now.
  [[nodiscard]] bool windowPanelOpen(const std::string& panelId) const;
  // Closes any open panel, then opens the settings window at the plugin's settings.
  // False when the settings window is unavailable, or the plugin is unknown, disabled, or
  // exposes no settings.
  [[nodiscard]] bool openPluginSettings(const std::string& pluginId);
  void closeSettingsWindow();
  // `userInput` and `activationToken` as for openSettingsWindow.
  void toggleSettingsWindow(
      std::string context = "", wl_output* output = nullptr, bool userInput = false, std::string activationToken = {}
  );
  void setAttachedPanelGeometryCallback(
      std::function<void(wl_output*, std::string_view, std::optional<AttachedPanelGeometry>)> callback
  );
  // Callback to query the bar surface rects on a given output, in output-local
  // coordinates. The click shield's input region excludes these rects so
  // clicks on bar widgets keep flowing to the bar while a panel is open.
  // An app dragged out of a panel must reach the surfaces below: the outside-click shield goes until the panel closes.
  void dropClickShield();
  // An outgoing Wayland drag keeps its panel surface as origin, but must hit apps below it until the receipt closes it.
  void suspendInputForOutgoingDrag(wl_surface* origin);
  void setClickShieldExcludeRectsProvider(std::function<std::vector<InputRect>(wl_output*)> provider);
  // Callback returning every bar wl_surface. Used to seed the focus
  // grab whitelist so bar widgets keep receiving clicks while a panel is open.
  void setFocusGrabBarSurfacesProvider(std::function<std::vector<wl_surface*>()> provider);
  // True while the on-screen keyboard is open: a floating panel then opens below it, so its field can be typed into.
  void setBelowKeyboardProvider(std::function<bool()> provider) { m_belowKeyboard = std::move(provider); }
  void setPanelClosedCallback(std::function<void()> callback);
  void setPanelOpenedCallback(std::function<void()> callback);
  // An open card grew or shrank to its content; on each frame of the change.
  void setPanelResizedCallback(std::function<void()> callback);
  void setAttachedPanelAvailabilityCallback(std::function<bool(wl_output*, std::string_view)> callback);
  void setBarConfigProvider(std::function<std::optional<BarConfig>(wl_output*, std::string_view)> provider);
  void setAttachedPanelBarSettledCallback(std::function<bool(wl_output*, std::string_view)> callback);
  // Told when an attached panel opens on a bar (before its first commit) and when it is gone after its close.
  void setAttachedPanelStateCallback(std::function<void(wl_output*, std::string_view, bool open)> callback);
  // The host bar's layer setting changed at runtime: the attached panel follows it.
  void onAttachedBarLayerChanged(wl_output* output, std::string_view barName, std::string_view layerSetting);
  // Fills the island anchor and source of a request that has none (IPC, keyboard), as a click on the island would.
  void setIslandSourceProvider(std::function<void(PanelOpenRequest&, std::string_view)> provider);
  // Called when an auto-hide bar finishes revealing for an attached panel open.
  void onAttachedBarRevealSettled(wl_output* output, std::string_view barName);

  // The panel is built at its first open or prewarm. `hosting` says what Panel::isPersistent() would.
  void registerPanel(
      const std::string& id, PanelSlot<Panel>::Factory factory, PanelHosting hosting = PanelHosting::Sheet
  );
  void registerPanel(const std::string& id, std::unique_ptr<Panel> content);
  // Teardown began: no panel is built from now on.
  void stopBuildingPanels();
  // Each registered panel id and whether it is built, sorted by id.
  [[nodiscard]] std::vector<std::pair<std::string, bool>> panelsBuilt() const;
  // Requests for `from` open `to` with `context` instead (the clipboard panel became a launcher mode).
  void setPanelAlias(std::string from, std::string to, std::string context);
  // Drops a previously registered panel, closing it first if it is open. Used to
  // retire plugin-backed panels on a plugin enable/disable/reload.
  void unregisterPanel(const std::string& id);
  // Every currently registered panel id (regular and persistent), unsorted.
  [[nodiscard]] std::vector<std::string> availablePanelIds() const;

  void openPanel(const std::string& panelId, PanelOpenRequest request = {});
  // Lays each panel out once offscreen, one per main-loop tick, so its first open finds its fonts loaded.
  void prewarmPanels(std::vector<std::string> panelIds);
  // The tracker of a gesture open came to rest: settle the sheet open, or drop it when closed.
  void finishTrackerOpen(bool open);
  void closePanel(bool animateClose = true);
  void togglePanel(const std::string& panelId, PanelOpenRequest request);
  // IPC-friendly overload: asks CompositorPlatform for preferred interactive output.
  void togglePanel(const std::string& panelId);

  bool onPointerEvent(const PointerEvent& event);
  bool onKeyboardEvent(const KeyboardEvent& event);

  // From the surface initialize until it is destroyed, the close animation included.
  [[nodiscard]] bool isOpen() const noexcept;
  // The open panel animates out; opening it again turns it around.
  [[nodiscard]] bool isClosing() const noexcept;
  [[nodiscard]] bool isOpenPanel(std::string_view panelId) const noexcept;
  [[nodiscard]] bool targetsAnotherOutput(std::string_view panelId, wl_output* triggerOutput) const;
  [[nodiscard]] bool isPanelTransitionActive() const noexcept;
  [[nodiscard]] bool isAttachedOpen() const noexcept;
  // The rounded corners of the open panel's body, for content that fills to its edge; 0 where the body joins the bar.
  [[nodiscard]] Radii bodyRadii() const;
  // Output the active panel is on; null when none is open.
  [[nodiscard]] wl_output* attachedPanelOutput() const noexcept;
  // Bar that opened the active panel; empty when none was recorded.
  [[nodiscard]] std::string_view attachedSourceBarName() const noexcept;
  [[nodiscard]] const std::string& activePanelId() const noexcept;
  [[nodiscard]] Panel* activePanel() const noexcept { return m_activePanel; }
  // The open panel card in output coordinates, when it is placed detached.
  [[nodiscard]] std::optional<InputRect> activePanelRect() const noexcept { return m_panelOutputInputRect; }
  // Retain the active host/keyboard seat and animate the card within its opt-in slot. The callback
  // replaces the panel's root model for the requested mode before we lay it out at the new size.
  bool morphModeCard(std::string_view panelId, float width, float height, const std::function<void()>& rebuild);

  // Screen y of the top of the island a vertical-bar sheet opened from.
  [[nodiscard]] std::int32_t activePanelIslandTop() const noexcept { return m_contentFit.desiredTopY; }
  // True when a panel is open and it reports the given context as active (e.g. control-center tab).
  [[nodiscard]] bool isActivePanelContext(std::string_view context) const noexcept;
  [[nodiscard]] std::optional<LayerPopupParentContext> popupParentContextForSurface(Surface* surface) const noexcept;
  [[nodiscard]] std::optional<LayerPopupParentContext> fallbackPopupParentContext() const noexcept;
  [[nodiscard]] std::optional<LayerPopupParentContext>
  popupParentContextForPanel(std::string_view panelId) const noexcept;
  // An activation token for a launch from the panel, so the launched app's window comes forward; empty without one.
  void requestActivationToken(std::string_view panelId, std::function<void(const std::string& token)> done) const;
  // A token for the click, touch or key press handled now, from the surface that took it, so the compositor lets an
  // app window of this shell come forward. A menu action runs after its popup is gone and the seat has forgotten
  // it; the token then names a live surface of this shell, which the compositor needs to match the key's focus.
  // `done` gets "" without xdg-activation.
  void requestUserActivationToken(std::function<void(std::string token)> done) const;
  // Runs `open` with the user's activation token when `userInput` asked for a window that is `windowOpen`, else at
  // once with "". The window itself decides what a token does: it only brings an existing window forward.
  void openWindowFromInput(bool userInput, bool windowOpen, std::function<void(std::string token)> open) const;
  // Toggles the panel the user picked in the launcher, on the launcher's output and bar, after the launcher closed: its
  // close would undo the open. An open app window (Wallpaper) comes forward instead of closing; its token is made now,
  // while the launcher's surface lives.
  void openFromLauncher(std::string panelId, std::string context);
  // A pressSerial of 0 is a keyboard or assistive activation: the panel's latest input serial backs the token.
  void requestActivationTokenForPress(
      std::string_view panelId, std::uint32_t pressSerial, std::function<void(std::string token)> done
  ) const;

  [[nodiscard]] RenderContext* renderContext() const noexcept { return m_renderContext; }
  [[nodiscard]] WaylandConnection* wayland() const noexcept;
  // The open panel's surface (the host surface), or null.
  [[nodiscard]] wl_surface* wlSurface() const noexcept { return m_wlSurface; }

  // Applies the shell's effective popup shadow settings to a panel-owned
  // context menu before it opens.
  void configureContextMenuPopup(ContextMenuPopup& popup) const;
  // Opens a menu under `anchor` (a node of the active panel), its right edge on the anchor's right edge, 8 below
  // (proto overlays.js power menu); `onActivate` receives the chosen entry's id.
  void openPanelMenu(std::vector<ContextMenuControlEntry> entries, const Node& anchor, float width,
                     std::function<void(std::int32_t)> onActivate);
  void setActivePopup(ContextMenuPopup* popup);
  void clearActivePopup();

  void refresh();
  // Refresh a single panel by id, whichever host owns it. Used by content that
  // knows which panel it belongs to (e.g. a plugin panel's new UI tree).
  void refreshPanel(std::string_view panelId);
  // Close a panel by id, whichever host owns it.
  void closePanelById(std::string_view panelId);
  // Arms the next frame tick for a panel by id, whichever host owns it. Requests
  // a redraw: that queues a frame and flags the frame callback to run the panel's
  // onFrameTick, so a panel can sustain its own animation loop without knowing
  // which host it lives in.
  void requestAnimationFrameForPanel(std::string_view panelId);
  // Reacts to a ConfigService reload while a panel is open: re-pulls the host bar's
  // per-panel-relevant config (attached background opacity), styling, and compositor
  // blur region. No-op when no panel is open.
  void onConfigReloaded();
  void onIconThemeChanged();
  void focusArea(InputArea* area);
  [[nodiscard]] InputDispatcher& inputDispatcher() noexcept { return m_inputDispatcher; }
  [[nodiscard]] const InputDispatcher& inputDispatcher() const noexcept { return m_inputDispatcher; }
  void requestUpdateOnly();
  void requestLayout();
  // One update once no control holds the pointer any more, for a page that must not change under a press.
  void updateOnRelease() noexcept { m_updateOnRelease = true; }
  // Concept C detail hop: the page grows out of its glass piece (open), or returns into it. A running hop turns around
  // or goes on with the new faces, from the shape and velocity on screen. False: nothing moves (no motion, no glass
  // pieces, a bar-attached panel, or the piece is gone), and the caller switches at once.
  [[nodiscard]] bool hopSheet(bool open, SheetHop face);
  // Drops a running hop where it is, without its `ended`: the caller shows another page at once.
  void dropSheetHop();
  void returnToPieces();
  // The session locks: hidden surfaces get no frames, so a close still running ends now.
  void endClosingPanels();
  // Requests a redraw on the active panel surface without re-running panel
  // update/layout. Used for reactive palette restyling.
  void requestRedraw();
  void requestFrameTick();
  void close();
  void beginAttachedPopup(Surface* surface);
  void endAttachedPopup(Surface* surface);
  // A dialog popup on `surface` dims the panel behind it (rulebook 9.10 scrim: window-modal on the parent only).
  void setDialogDim(Surface* surface, bool dimmed);

  // PopupGrabHost. PopupSurface enrolls itself with us while our focus_grab
  // is active so the compositor doesn't fire `cleared` when the user
  // interacts with a popup opened from inside the panel.
  void registerPopupSurface(wl_surface* surface) override;
  void unregisterPopupSurface(wl_surface* surface) override;

  void registerIpc(IpcService& ipc);

  [[nodiscard]] bool sheetHopping() const noexcept { return m_hop.has_value(); }
  // True while a pour or grow moves the piece: the pour owns its position, scale and opacity.
  [[nodiscard]] bool pieceInMotion(const Node& piece) const {
    return m_pieceRest.contains(&piece) || (m_parked != nullptr && m_parked->m_pieceRest.contains(&piece));
  }

private:
  static PanelManager* s_instance;

  void buildScene(std::uint32_t width, std::uint32_t height);
  void prepareFrame(bool needsUpdate, bool needsLayout);
  void applyPendingPanelFocus();
  void destroyPanel();
  void destroyPanelNow();
  void onOutputRemoved(wl_output* output);
  // `fn` for a callback of the sheet in hand now: it runs with that sheet in hand, also after the sheet retired, and
  // not at all once it is gone.
  template <typename Fn> [[nodiscard]] auto onSheet(Fn fn) {
    return [this, id = m_sheetId, fn = std::move(fn)](auto... args) {
      if (id == m_sheetId) {
        fn(args...);
      } else if (m_parked != nullptr && m_parked->m_sheetId == id) {
        exchangeSheets();
        fn(args...);
        exchangeSheets();
      }
    };
  }
  void exchangeSheets();
  // Puts an empty sheet in hand.
  void resetSheet();
  // True for the panel in hand during its close, and for the retiring panel in its own callbacks.
  [[nodiscard]] bool closing() const noexcept { return m_retiring || m_lifecycle.closing(); }
  // The close motion of the sheet in hand landed: its surface goes on a later turn, unless the panel reopened.
  [[nodiscard]] std::function<void()> closeEnd();
  void endClose(std::uint32_t sheetId, LatestRequest::Ticket gen);
  // Runs onClose and destroys the scene and the surface of `sheet`, which the lifecycle has already let go.
  void tearDown(PanelSheet& sheet);
  // Another panel opens: the one in hand goes on returning to its source as the retiring panel, without input.
  void retirePanel();
  // Closes the panel in hand for another one; true when it is still returning.
  bool closeForSuccessor();
  void dropInput();
  void closeMenus();
  void endRetiring();
  // `panelId` is still returning on `request`'s output: turns it around. False when it has to open anew.
  bool reopenReturning(std::string_view panelId, const PanelOpenRequest& request);
  void takeInput();
  void bindInputDispatcher();
  void relaxKeyboardLater(LayerShellKeyboard mode);
  void turnCloseAround();
  // Same edge of the same bar: only one panel at a time shapes the bar around it.
  [[nodiscard]] static bool sameBar(const PanelSheet& a, const PanelSheet& b);
  void endInitialization(bool ok);
  // Called before the panel surface commits so outside-click dismissal is ready
  // for its first frame. The panel rect is excluded separately because
  // same-layer stacking order is compositor-defined.
  void activateClickShield(LayerShellLayer layer);
  // The active panel's layer when it is not attached to a bar.
  [[nodiscard]] LayerShellLayer floatingLayer() const;
  // Called AFTER the panel surface is mapped so the panel wl_surface is
  // available for the whitelist. No-op when focus-grab is unavailable.
  void activateFocusGrab();
  void applyKeyboardRelaxation(LayerShellKeyboard mode);
  void addFocusGrabWhitelistSurfaces(FocusGrab& grab, wl_surface* excludedSurface);
  [[nodiscard]] bool isFocusGrabWhitelistSurface(wl_surface* surface) const;
  [[nodiscard]] wl_surface* liveShellSurface() const;
  void deactivateOutsideClickHandlers();
  void applyAttachedReveal(float progress);
  void applyDetachedReveal(float progress);
  // Island-to-sheet morph through the compositor; false (nothing started) without a source island or dsk support.
  bool startDetachedMorph();
  void bindTrackerOpen(const DskSurfaceClient::Value& islandClip);
  void settleDetachedMorph();
  bool startDetachedMorphClose();
  void animateMorphClip(DskSurfaceClient::Curve curve);
  // The compositor draws the sheet's hairline while a clip cuts the bg box edge, in the bg border's colour.
  void sendSheetStroke();
  [[nodiscard]] bool sheetShadowOn() const;
  // Whether the panel draws its shadow itself, in m_panelShadowNode.
  [[nodiscard]] bool ownShadowOn() const;
  void setSheetElevation(bool on);
  void restSheetClip();
  // Grows or shrinks a detached card as one compositor clip on the move spring; false = no dsk surface.
  // `slide`: how much lower the content rested before.
  bool morphCardHeight(std::uint32_t target, float slide = 0.0F);
  void slideContent(float by, const desk::motion::SpringConfig& spring);
  [[nodiscard]] InputRect modeCardRect(std::int32_t width, std::int32_t height) const;
  void configureModeCardSlot(std::uint32_t backingWidth, std::uint32_t backingHeight);
  void applyModeCardRect(InputRect rect);

  bool startDetachedScaleOpen();
  // Surface: the compositor fades the surface. Pieces: the pieces fade themselves (piece glass ignores the surface
  // opacity), now or after the content gate.
  enum class ScaleOpenFade : std::uint8_t { Surface, Pieces, GatedPieces };
  bool startScaleOpen(ScaleFrom from, ScaleOpenFade fade = ScaleOpenFade::Surface);
  void fadePiecesIn(bool gated);
  // Fade the glass (PieceRest::v) and the content of `piece` in, each from where it is.
  void fadePieceGlass(Node& piece);
  void fadePieceContent(Node& piece, int staggerIndex = 0);
  // The glass (motion) or the content of `piece` is in place; layout has the piece back once both are.
  void landPiece(const Node* piece, AnimationManager::Id PieceRest::* part);
  [[nodiscard]] std::vector<Node*> visiblePieces() const;
  bool startGrowOpen();
  bool startDetachedScaleClose();
  // Glass pieces pour out of the panel's top edge, top piece first, and back on close (concept C).
  bool startPiecesOpen();
  bool ensureDsk();
  PieceRest& pieceRest(Node& piece, bool open);
  bool startPiecesClose();
  void pourPieces(bool open);
  [[nodiscard]] DskSurfaceClient::Value detachedScaleShift(double scale) const;
  [[nodiscard]] static desk::motion::SpringConfig fadeSpring(bool in);
  void fadeSceneRoot(bool in, std::function<void()> onDone = {});
  // The whole sheet, glass and content, crosses in place: reduced motion, or nothing that could move it.
  void fadeSheet(bool in, std::function<void()> onDone = {});
  void showContentGate();
  [[nodiscard]] DskSurfaceClient::Value detachedSheetRect() const;
  // detachedSheetRect() once a content-fitted card has its target height.
  [[nodiscard]] DskSurfaceClient::Value targetSheetRect() const;
  // How far below its slot's top a content-fitted card of this height sits.
  [[nodiscard]] std::int32_t cardOffset(std::uint32_t height) const;
  [[nodiscard]] DskSurfaceClient::Curve openCurve() const;
  [[nodiscard]] const Tokens::Spring& openSpringToken() const;
  // Floating panel material: the island's glass for a panel grown from one, else shell.panel transparency.
  [[nodiscard]] float detachedBackgroundOpacity() const;
  // The detached fill: the material role; the compositor draws the tint and its density.
  [[nodiscard]] ColorSpec detachedFill() const;
  [[nodiscard]] ColorSpec detachedBorder(float backgroundOpacity) const;
  void bindBackdrop();
  // Shows the open sheet's ink, glass and fill again after a palette or glass change.
  void refreshSheet();
  // dsk v32: the compositor draws the glass of sheetRole() and names its ink.
  [[nodiscard]] bool roleGlass() const;
  [[nodiscard]] glass::Role sheetRole() const;
  void takeSheetInk(glass::Ink ink, bool animate);
  void showSheetInk(bool animate = false);
  // True when the compositor draws this sheet's tint (dsk v9); the sheet then paints no material fill.
  [[nodiscard]] bool compositorTint() const;
  // The sheet tint alpha: the island tint, or the solid fill's alpha under reduce transparency.
  [[nodiscard]] float sheetTintAlpha() const;
  // Sends the sheet's role, or the island glass to a compositor without roles, to the body card, the pieces and the
  // surface.
  void sendSheetGlass();
  [[nodiscard]] bool piecesActive() const;
  void syncGlassPieces(bool material);
  // Attached panels keep the bar-joined radius; floating panels are sheets (component.sheet.radius).
  [[nodiscard]] float panelRadius() const;
  void startAttachedOpenAnimation();
  // The attached reveal on compositor springs: the surface slides by `travel` px under a clip that stays put at the
  // bar edge. False without dsk or with reduced motion; the shell reveal runs then.
  [[nodiscard]] bool attachedRevealOnCompositor() const;
  [[nodiscard]] double attachedRevealMaxTravel() const;
  [[nodiscard]] DskSurfaceClient::Value attachedRevealShift(double travel) const;
  [[nodiscard]] DskSurfaceClient::Value attachedRevealClip(double travel) const;
  void startAttachedClose();
  // Slides the attached surface between hidden (0) and shown (1) on the compositor, from where it is.
  void slideAttached(bool shown);
  void publishAttachedPanelGeometry(float revealProgress);
  // Restyle the attached-panel decoration nodes (bg fill, drop shadow)
  // using the cached attached background opacity and bar position. Geometry/positions are not touched.
  // Safe to call any time after buildScene has run.
  void applyAttachedDecorationStyle();
  // The body glass: the detached sheet's dsk clip while the compositor clips it at rest (v24), else a card of the body
  // cut to the reveal clip; none beside glass pieces.
  void applyPanelCompositorBlur(int bodyX, int bodyY, int bodyW, int bodyH, int clipX, int clipY, int clipW, int clipH);
  // The one place m_bodyGlass changes: leaving a mode clears what it sent.
  void setBodyGlass(BodyGlass next);
  void sendBodyCard();
  // applyPanelCompositorBlur again with its last input.
  void reapplyBodyGlass();
  // Positions the background, shadows, and content node around the current card and sets
  // the content size the panel lays out at.
  void placePanelChrome();
  // Tells the compositor which band of the tall slot can show pixels: the card, or all of it during a hop.
  void sendCardBand();
  // After a layout during a hop: takes the ends of the hop's path from it.
  void routeSheetHop();
  void placeSheetHop();
  void finishSheetHop();
  // Lays out the active panel; a content-fitted panel is then measured, its card animated
  // toward the fitted height, and its content laid out again at that height.
  void layoutActivePanel(Renderer& renderer);
  // Moves and resizes the visible card inside the fixed content-fit slot, along with the
  // input region, click-shield rect, attached-bar geometry, and blur. Returns false when
  // the height is unchanged.
  bool setCardHeight(std::uint32_t height);

  CompositorPlatform* m_platform = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  std::function<void(std::string, std::string)> m_openSettingsWindow;
  std::function<bool()> m_settingsWindowOpen;
  struct WindowPanel {
    std::function<void(bool, wl_output*, std::string)> open;
    std::function<void()> close;
    std::function<bool()> isOpen;
  };
  std::unordered_map<std::string, WindowPanel> m_windowPanels;
  void openWindowPanel(const WindowPanel& window, bool toggle, const PanelOpenRequest& request) const;
  // A geometry update may set the panel's pointer region: not during an outgoing drag, nor on a closing Shelf.
  [[nodiscard]] bool mayRestoreInputRegion() const;
  std::function<void(std::string, std::string)> m_openWidgetSettings;
  std::function<bool(std::string)> m_openPluginSettings;
  std::function<void()> m_closeSettingsWindow;
  std::function<void(std::string, wl_output*, std::string)> m_toggleSettingsWindow;
  std::function<void()> m_closeDesktopWidgetsEditor;
  std::function<void(wl_output*, std::string_view, std::optional<AttachedPanelGeometry>)>
      m_attachedPanelGeometryCallback;
  std::function<std::vector<InputRect>(wl_output*)> m_clickShieldExcludeRectsProvider;
  std::function<std::vector<wl_surface*>()> m_focusGrabBarSurfacesProvider;
  std::function<bool()> m_belowKeyboard;
  std::function<void()> m_panelClosedCallback;
  std::function<void()> m_panelOpenedCallback;
  std::function<void()> m_panelResizedCallback;
  std::function<bool(wl_output*, std::string_view)> m_attachedPanelAvailabilityCallback;
  std::function<std::optional<BarConfig>(wl_output*, std::string_view)> m_barConfigProvider;
  std::function<void(wl_output*, std::string_view, bool)> m_attachedPanelStateCallback;
  std::function<bool(wl_output*, std::string_view)> m_attachedPanelBarSettledCallback;
  std::function<void(PanelOpenRequest&, std::string_view)> m_islandSourceProvider;
  PanelClickShield m_clickShield;
  PersistentPanelHost m_persistentHost;
  std::unique_ptr<FocusGrab> m_focusGrab;
  std::unordered_set<wl_surface*> m_focusGrabPopupSurfaces;

  Signal<>::ScopedConnection m_glassPaletteConn;
  Signal<>::ScopedConnection m_glassToneConn;
  // One for the panel in hand and one for a retiring panel. The panels keep the pointer between opens, so both live as
  // long as the manager; m_panels own nodes and go first.
  std::array<std::shared_ptr<AnimationManager>, 2> m_animationPool;
  // The retiring panel, between onSheet calls.
  std::unique_ptr<PanelSheet> m_parked;
  std::uint32_t m_lastSheetId = 0;
  InputDispatcher m_inputDispatcher;

  std::unordered_map<std::string, PanelSlot<Panel>> m_panels;
  // The sheet panel behind `id`, built now if it was not; null when there is none.
  [[nodiscard]] Panel* getOrBuildPanel(const std::string& id);
  // Active panel unregistered while its surface was initializing; destroyed once the open finishes.
  std::unique_ptr<Panel> m_retiredActivePanel;
  std::unordered_map<std::string, std::pair<std::string, std::string>> m_panelAliases;

  [[nodiscard]] float attachedRevealTravelPx() const;
  Timer m_keyboardRelaxTimer;
  void prewarmNext();
  Timer m_prewarmTimer;
  std::vector<std::string> m_prewarmQueue;
  void startContentGate();
  void gateContentOnTravel();
  void passContentGate();
  // The content half of a Return (`in` false) and of the open that turns it around.
  void fadeContent(bool in);
  struct PendingOpen {
    std::string panelId;
    PanelOpenRequest request;
    std::string context;
    std::string sourceBarName;
  };
  panel_lifecycle::Lifecycle<PendingOpen> m_lifecycle;
  bool m_pointerInside = false;
  bool m_updateOnRelease = false;
  std::size_t m_attachedPopupCount = 0;
  std::size_t m_dialogCount = 0;
  ContextMenuPopup* m_activePopup = nullptr;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
