#pragma once

#include "bar/bar_settings.h"
#include "bar/bar_widget_config.h"
#include "config/config_types.h"
#include "core/ui_phase.h"
#include "ipc/ipc_invocation_context.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "shell/bar/bar_symbol_margin.h"
#include "bar/widget_action.h"
#include "bar/widget_gesture.h"
#include "ui/palette.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

class AnimationManager;
class Box;
class InputArea;
struct ContextMenuPopupRequest;
struct PointerEvent;
struct PopupAnchorRect;

namespace noctalia::bar {
  class WidgetActionDispatcher;
}

class Widget {
public:
  // Whether a panel action opens the panel or toggles it.
  enum class PanelActivation : std::uint8_t { Toggle, Open };

  using UpdateCallback = std::function<void()>;
  using PlacementCallback = std::function<void()>;
  using RedrawCallback = std::function<void()>;
  using FrameTickRequestCallback = std::function<void()>;
  using PanelToggleCallback = std::function<void(
      std::string_view panelId, std::string_view context, std::optional<float> anchorSurfaceX,
      std::optional<float> anchorSurfaceY, PanelActivation activation, bool userInput
  )>;

  virtual ~Widget();

  virtual void create() = 0;
  void layout(Renderer& renderer, float containerWidth, float containerHeight) {
    UiPhaseScope layoutPhase(UiPhase::Layout);
    m_barWidth = containerWidth;
    m_barHeight = containerHeight;
    doLayout(renderer, containerWidth, containerHeight);
    measureSymbol(renderer);
    syncOuterFromRoot();
    // An image resolves its texture when it is laid out, and most widgets only size theirs.
    if (m_innerRoot != nullptr && m_innerRoot->visible() && m_innerRoot->participatesInLayout()) {
      m_innerRoot->layout(renderer);
    }
  }
  void update(Renderer& renderer) {
    UiPhaseScope updatePhase(UiPhase::Update);
    doUpdate(renderer);
    syncOuterFromRoot();
  }
  // The bar has put the widget in its place: called after every layout and every placement of the bar.
  virtual void placed() {}
  virtual void onFrameTick(float deltaMs) { (void)deltaMs; }
  [[nodiscard]] virtual bool needsFrameTick() const { return false; }
  // True when the widget renders a value that changes every second. The bar uses
  // this to decide whether it needs second-precision time ticks at all.
  [[nodiscard]] virtual bool wantsSecondTicks() const { return false; }
  // The part of the widget that stands for this panel now, where it opens; none: the whole widget, for a press on it.
  [[nodiscard]] virtual const Node* panelSource(std::string_view panelId) const {
    (void)panelId;
    return nullptr;
  }
  [[nodiscard]] virtual bool onPointerEvent(const PointerEvent& event) {
    (void)event;
    return false;
  }

  // The widget is a whole island: it reaches the island's ends, and the island follows its vacant().
  [[nodiscard]] virtual bool isWholeIsland() const noexcept { return false; }
  // It has nothing to show now but keeps its room; its island is not drawn.
  [[nodiscard]] virtual bool vacant() const noexcept { return false; }
  // How far a whole island is drawn past the widget's ends now. Only its look: nothing makes room for it.
  struct IslandSwell {
    float start = 0.0F;
    float end = 0.0F;
  };
  [[nodiscard]] virtual IslandSwell islandSwell() const noexcept { return {}; }

  [[nodiscard]] virtual bool noGapAroundMe() const noexcept { return false; }
  // Layout-only or non-interactive bar widgets: clicks pass through to bar dead-zone handlers.
  [[nodiscard]] virtual bool isBarClickThrough() const noexcept { return m_nonInteractive; }
  // Widgets with interactive sub-items (workspaces, taskbar, tray) manage hover per item and
  // opt out of the bar's generic whole-widget hover highlight.
  [[nodiscard]] virtual bool wantsBarHoverHighlight() const noexcept { return !m_nonInteractive; }
  // Whether the hover box tints while the widget is hovered. The box still sizes the hit target.
  [[nodiscard]] virtual bool wantsBarHoverTint() const noexcept { return true; }

  // The node this widget built. Widgets size and position it in doLayout().
  [[nodiscard]] Node* root() const noexcept { return m_innerRoot; }
  // The node the bar mounts: a transparent InputArea wrapping root(), carrying gesture actions.
  [[nodiscard]] Node* outerNode() const noexcept { return m_outer ? m_outer.get() : m_outerPtr; }
  [[nodiscard]] float width() const noexcept;
  [[nodiscard]] float height() const noexcept;

  std::unique_ptr<Node> releaseRoot();

  // Merges the four binding layers and installs handlers on the gesture area. Re-runs on reload.
  void resolveGestureBindings(
      std::string_view widgetType, const WidgetConfig* widgetConfig,
      const noctalia::bar::WidgetActionBindings::ActionTable* barActions, std::string_view barContext,
      const noctalia::bar::WidgetActionDispatcher* dispatcher
  );
  void
  applyCommonOptions(const CommonWidgetOptions& options, FontWeight barFontWeight, const std::string& barFontFamily);
  void setActionContext(IpcInvocationContext context) { m_actionContext = std::move(context); }
  [[nodiscard]] const noctalia::bar::WidgetActionBindings& gestureBindings() const noexcept {
    return m_gestureBindings;
  }

  void setAnimationManager(AnimationManager* mgr) noexcept;
  void setUpdateCallback(UpdateCallback callback);
  void setPlacementCallback(PlacementCallback callback);
  void setRedrawCallback(RedrawCallback callback);
  void setFrameTickRequestCallback(FrameTickRequestCallback callback);
  void setPanelToggleCallback(PanelToggleCallback callback);
  void setContentScale(float scale) noexcept { m_contentScale = scale; }
  [[nodiscard]] float contentScale() const noexcept { return m_contentScale; }
  [[nodiscard]] float fontScale() const noexcept { return m_contentScale; }
  void setLabelFontWeight(FontWeight fontWeight) noexcept { m_labelFontWeight = fontWeight; }
  [[nodiscard]] FontWeight labelFontWeight() const noexcept { return m_labelFontWeight; }
  void setLabelFontFamily(std::string family) noexcept { m_labelFontFamily = std::move(family); }
  [[nodiscard]] const std::string& labelFontFamily() const noexcept { return m_labelFontFamily; }
  // This widget is one symbol: the bar lays it out by the drawn part of `symbol` (empty: of the one it shows), not by
  // its square box (bar_symbol_margin.h).
  void setSymbol(std::string_view symbol) noexcept { m_symbol = symbol; }
  void setConfigName(std::string name) { m_configName = std::move(name); }
  [[nodiscard]] std::string_view configName() const noexcept { return m_configName; }
  // Bar-owned gate: when false the bar never shows this widget's tooltips; widgets keep setting their content.
  [[nodiscard]] bool showsTooltip() const noexcept { return m_showTooltip; }

  // Bar-owned dirty flags for incremental updates: a widget's requestUpdate() only re-runs
  // update()/layout() on dirty widgets rather than every widget in the bar.
  void markBarUpdateDirty() noexcept { m_barUpdateDirty = true; }
  [[nodiscard]] bool barUpdateDirty() const noexcept { return m_barUpdateDirty; }
  [[nodiscard]] bool consumeBarUpdateDirty() noexcept { return std::exchange(m_barUpdateDirty, false); }
  void markBarLayoutDirty() noexcept { m_barLayoutDirty = true; }
  [[nodiscard]] bool barLayoutDirty() const noexcept { return m_barLayoutDirty; }
  [[nodiscard]] bool consumeBarLayoutDirty() noexcept { return std::exchange(m_barLayoutDirty, false); }

  void setBarCapsuleSpec(WidgetBarCapsuleSpec spec) noexcept { m_barCapsuleSpec = std::move(spec); }
  void setWidgetForeground(std::optional<ColorSpec> color) noexcept { m_widgetForeground = color; }
  void setWidgetIconColor(std::optional<ColorSpec> color) noexcept { m_widgetIconColor = color; }
  void setNonInteractive(bool nonInteractive) noexcept;
  [[nodiscard]] bool nonInteractive() const noexcept { return m_nonInteractive; }
  // Bar-owned: blocks all pointer input while the member is clipped out of a collapsed accordion.
  void setBarPointerSuppressed(bool suppressed) noexcept;
  [[nodiscard]] bool barPointerSuppressed() const noexcept { return m_barPointerSuppressed; }
  [[nodiscard]] const WidgetBarCapsuleSpec& barCapsuleSpec() const noexcept { return m_barCapsuleSpec; }
  void setBarCapsuleScene(Node* shell, Box* box) noexcept;
  [[nodiscard]] Node* barCapsuleShell() const noexcept { return m_capsuleShell; }
  [[nodiscard]] Box* barCapsuleBox() const noexcept { return m_capsuleBox; }
  void setBarHoverBox(Box* box) noexcept { m_hoverBox = box; }
  [[nodiscard]] Box* barHoverBox() const noexcept { return m_hoverBox; }
  void setBarHoverProgress(float progress) noexcept { m_hoverProgress = progress; }
  [[nodiscard]] float barHoverProgress() const noexcept { return m_hoverProgress; }
  void setBarPressProgress(float progress) noexcept { m_pressProgress = progress; }
  [[nodiscard]] float barPressProgress() const noexcept { return m_pressProgress; }
  void setBarHoverAnimation(AnimationManager::Id id) noexcept { m_hoverAnim = id; }
  [[nodiscard]] AnimationManager::Id barHoverAnimation() const noexcept { return m_hoverAnim; }
  // {x, y, width, height} of `node` on its surface, from the centre: a press scale leaves that in place.
  [[nodiscard]] static std::array<float, 4> unpressedRect(const Node& node) noexcept {
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(&node, node.width() * 0.5F, node.height() * 0.5F, x, y);
    return {x - node.width() * 0.5F, y - node.height() * 0.5F, node.width(), node.height()};
  }
  // Outermost node for flex layout (capsule shell when enabled).
  [[nodiscard]] Node* layoutBoundsNode() const noexcept {
    return m_capsuleShell != nullptr ? m_capsuleShell : outerNode();
  }
  [[nodiscard]] float resolvedBarCapsuleRadius(float width, float height) const noexcept;

  // Whether the bar should paint the decorative capsule for this frame (spec enabled + visible ink).
  [[nodiscard]] virtual bool shouldShowBarCapsule() const;

  // Resolved primary label color: `[widget.*] color` when set, else `capsule_foreground` when capsule styling is
  // enabled, else `fallback` (e.g. colorSpecFromRole(OnSurface)).
  [[nodiscard]] ColorSpec widgetForegroundOr(const ColorSpec& fallback) const noexcept;
  // Resolved icon color: the capsule group's foreground when the group has one, else the label color chain.
  [[nodiscard]] ColorSpec widgetIconColorOr(const ColorSpec& fallback) const noexcept;

protected:
  void requestUpdate();
  void requestRedraw();
  void requestFrameTick();
  // One frame of a size animation: root() gets this size and keeps its content as it is laid out, and the bar only
  // places its widgets again.
  void resizeLaidOut(float width, float height);
  void requestPanelToggle(
      std::string_view panelId, std::string_view context = {}, std::optional<float> anchorSurfaceX = std::nullopt,
      std::optional<float> anchorSurfaceY = std::nullopt, PanelActivation activation = PanelActivation::Toggle,
      bool userInput = false
  );
  // What a popup of `item`, a node of this widget, hangs from: the item across the bar's whole thickness.
  [[nodiscard]] PopupAnchorRect popupAnchor(const Node& item, std::string_view barPosition) const;
  // Hangs the menu of `item`, a node of this widget, off the bar at `barPosition`, at this bar's content scale.
  void placeMenu(ContextMenuPopupRequest& request, const Node& item, std::string_view barPosition) const;
  void setRoot(std::unique_ptr<Node> root);
  void clearReleasedRoot() noexcept {
    m_outerPtr = nullptr;
    m_innerRoot = nullptr;
    m_gestureArea = nullptr;
  }
  // Runs the action bound to `gesture`, if any. Returns whether it was handled.
  bool dispatchGesture(noctalia::bar::Gesture gesture);
  // Called just before a bound action runs, so a widget can snapshot state for an optimistic
  // update. Match on `action` when the update only makes sense for one verb.
  virtual void onGestureDispatch(noctalia::bar::Gesture gesture, const noctalia::bar::WidgetAction& action) {
    (void)gesture;
    (void)action;
  }
  virtual void doLayout(Renderer& renderer, float containerWidth, float containerHeight) = 0;
  virtual void doUpdate(Renderer& renderer) { (void)renderer; }

  float m_contentScale = 1.0F;
  FontWeight m_labelFontWeight = FontWeight::Medium;
  std::string m_labelFontFamily; // empty = inherit renderer-global family
  std::string m_configName;
  bool m_showTooltip = true;
  AnimationManager* m_animations = nullptr;
  UpdateCallback m_updateCallback;
  PlacementCallback m_placementCallback;
  RedrawCallback m_redrawCallback;
  FrameTickRequestCallback m_frameTickRequestCallback;
  PanelToggleCallback m_panelToggleCallback;
  WidgetBarCapsuleSpec m_barCapsuleSpec{};
  std::optional<ColorSpec> m_widgetForeground;
  std::optional<ColorSpec> m_widgetIconColor;
  bool m_nonInteractive = false;
  bool m_barPointerSuppressed = false;
  Node* m_capsuleShell = nullptr;
  Box* m_capsuleBox = nullptr;
  Box* m_hoverBox = nullptr;
  float m_hoverProgress = 0.0F;
  float m_pressProgress = 0.0F;
  AnimationManager::Id m_hoverAnim = 0;

private:
  float m_barWidth = 0.0F;
  float m_barHeight = 0.0F;
  std::optional<std::string_view> m_symbol;
  bar_symbol_margin::Drawn m_drawn;
  float m_renderScale = 1.0F;

  void installGestureHandlers();
  [[nodiscard]] bool bindingRepeatsEveryScrollStep(noctalia::bar::Gesture gesture) const;
  // An enabled InputArea captures hover (and the highlight) even with no accepted buttons, so the
  // wrapper stays inert until something is actually bound to it.
  void updateGestureAreaEnabled() noexcept;
  void syncOuterHitTestVisible() noexcept;
  // The wrapper carries no geometry or visibility of its own; it mirrors root(), which widgets
  // size in doLayout() and hide in doUpdate() (hide_when_no_media, hide_when_off, ...).
  // frameSize: the size is one frame of an animation, so it asks for no layout.
  void syncOuterFromRoot(bool frameSize = false) noexcept;
  void measureSymbol(Renderer& renderer);

  // m_outer owns m_innerRoot as its only child until releaseRoot() hands it to the bar.
  std::unique_ptr<Node> m_outer;
  Node* m_outerPtr = nullptr;
  Node* m_innerRoot = nullptr;
  InputArea* m_gestureArea = nullptr;
  // The widget's own root area and what it claimed before any binding was applied.
  InputArea* m_innerArea = nullptr;
  std::uint32_t m_innerBaseButtons = 0;
  std::uint32_t m_innerBaseScrollDirections = 0;
  noctalia::bar::WidgetActionBindings m_gestureBindings;
  const noctalia::bar::WidgetActionDispatcher* m_actionDispatcher = nullptr;
  IpcInvocationContext m_actionContext;
  bool m_barUpdateDirty = true;
  bool m_barLayoutDirty = true;
};
