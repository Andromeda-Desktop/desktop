#pragma once

#include "config/panel_placement.h"
#include "core/ui_phase.h"
#include "render/scene/node.h"
#include "ui/style.h"
#include "wayland/layer_surface.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <source_location>
#include <string>
#include <string_view>

class AnimationManager;
class InputArea;
struct PointerEvent;
class Renderer;

class Panel {
public:
  // `owner` is the panel's own source file: the frames and pixels of its surface count for it.
  explicit Panel(std::source_location owner = std::source_location::current()) : m_owner(owner) {}
  virtual ~Panel() = default;
  [[nodiscard]] std::source_location owner() const noexcept { return m_owner; }

  virtual void create() = 0;
  void layout(Renderer& renderer, float width, float height) {
    UiPhaseScope layoutPhase(UiPhase::Layout);
    doLayout(renderer, width, height);
  }
  void update(Renderer& renderer) {
    UiPhaseScope updatePhase(UiPhase::Update);
    doUpdate(renderer);
  }
  virtual void onFrameTick(float deltaMs) { (void)deltaMs; }
  // Only an explicit trigger on another output can move an opted-in layer. A held interaction stays put.
  enum class OutputPolicy { Shared, FollowTrigger, Hold };
  [[nodiscard]] virtual OutputPolicy outputPolicy() const { return OutputPolicy::Shared; }
  virtual void onOpen(std::string_view context) { (void)context; }
  // The user or the shell dismissed it: it animates out, or comes back when it is opened again before onClose().
  virtual void onCloseStarted() {}
  virtual void onClose() {}
  // Snapshot interaction state before a same-panel output continuation tears down its scene.
  virtual void beforeOutputRetarget() {}
  virtual void onIconThemeChanged() {}
  virtual void scrollFocusedInputIntoView(InputArea* area) { (void)area; }
  // The empty context is the panel's first page, the only one here.
  [[nodiscard]] virtual bool isContextActive(std::string_view context) const { return context.empty(); }
  // The page or tab the open panel shows, as its open context names it; empty when it has none.
  [[nodiscard]] virtual std::string activeContext() const { return {}; }
  // The open context that brings this panel back as it is now after a shell restart (docs/resilience.md §7).
  [[nodiscard]] virtual std::string handoffContext() const { return activeContext(); }
  [[nodiscard]] virtual bool handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) {
    (void)sym;
    (void)modifiers;
    (void)pressed;
    (void)preedit;
    return false;
  }
  [[nodiscard]] virtual bool dismissTransientUi() { return false; }
  [[nodiscard]] virtual bool deferExternalRefresh() const { return false; }
  [[nodiscard]] virtual bool deferPointerRelayout() const { return false; }

  [[nodiscard]] virtual float preferredWidth() const = 0;
  [[nodiscard]] virtual float preferredHeight() const = 0;
  // Opt-in backing surface for a panel with two card sizes. The preferred extent still describes
  // the first visible card. Ordinary panels and platforms without native sheet clipping are unchanged.
  struct CardSlotSize { float width; float height; };
  [[nodiscard]] virtual std::optional<CardSlotSize> modeCardSlotSize() const { return std::nullopt; }

  // Span the output's available extent on this axis (floating panels only). The
  // surface is dual-anchored with a requested size of 0 so the compositor
  // assigns the size, subtracting every exclusive zone on the output; the
  // preferred size is then only the fallback if no size is ever assigned.
  [[nodiscard]] virtual bool fillsWidth() const noexcept { return false; }
  [[nodiscard]] virtual bool fillsHeight() const noexcept { return false; }
  // Content-fitted height: the panel shows at its content's height plus padding, up to
  // preferredHeight(), which becomes the maximum. The surface is sized for that maximum
  // once at open and only the visible card inside it follows the content, because
  // resizing a layer surface blanks it for a frame on most compositors.
  [[nodiscard]] virtual bool fitsContentHeight() const noexcept { return false; }
  // Centre-screen placement only: > 0 pins the card top at this fraction of the output height and grows it down.
  [[nodiscard]] virtual float centerTopFraction() const noexcept { return 0.0F; }
  // The same at this many logical px from the output's top, in place of the fraction.
  [[nodiscard]] virtual float centerTopInset() const noexcept { return 0.0F; }
  // Natural height of the content laid out at `contentWidth`, without padding. Called
  // after layout() and only when fitsContentHeight() is true; may leave the content laid
  // out at that height, so the caller lays it out again.
  [[nodiscard]] virtual float measureContentHeight(Renderer& renderer, float contentWidth) {
    (void)renderer;
    (void)contentWidth;
    return 0.0F;
  }
  [[nodiscard]] virtual bool hasDecoration() const { return true; }
  // True: the panel draws no sheet; each node marked with Node::setGlassPiece is its own glass shape.
  [[nodiscard]] virtual bool usesGlassPieces() const { return false; }
  // One piece from edge to edge: its glass shows the sheet's edges, so a change of height moves them.
  [[nodiscard]] virtual bool pieceIsSheet() const { return false; }
  // The corner radius of that piece while it is `height` high.
  [[nodiscard]] virtual float sheetPieceRadius(float height) const {
    (void)height;
    return 0.0F;
  }
  // The role of the panel's glass, sheet and pieces alike (protocol/glass_role.h).
  [[nodiscard]] virtual glass::Role glassRole() const { return glass::Role::Panel; }
  // How glass pieces pour in on open: each piece travels xShare of its x distance to the anchor (the pieces' right
  // end, or left start when towardLeft) and yShare of its y distance to the surface top plus lift px, from fromScale.
  // Grow: the pieces as one group grow out of the open request's source rect and return into it (proto M.grow, P19);
  // without a source rect they pour. Scale: a short scale-up in place with the pieces fading in, for a panel opened
  // often (launcher), where travel from the source is more motion than it needs.
  enum class PourMotion : std::uint8_t { Pour, Grow, Scale };
  struct PiecePour {
    float fromScale = Tokens::motionFaceScale;
    float xShare = Tokens::motionPourXShare;
    float yShare = Tokens::motionPourYShare;
    float lift = 0.0F;
    bool towardLeft = false;
    PourMotion motion = PourMotion::Pour;
  };
  [[nodiscard]] virtual PiecePour piecePour() const { return {}; }
  // False: the content reaches the card edge; the panel insets its own rows.
  [[nodiscard]] virtual bool padsContent() const noexcept { return true; }
  // The inset a padded panel keeps around its content (logical px, before contentScale).
  [[nodiscard]] virtual float contentPadding() const noexcept { return Style::panelPadding; }
  [[nodiscard]] virtual LayerShellLayer layer() const { return LayerShellLayer::Top; }
  // Keyboard focus policy. `None` means the panel never takes keyboard focus, so the
  // app the user is typing into keeps it — that also rules out outside-click
  // dismissal, which needs either the click shield (it would swallow the click meant
  // for the app) or a compositor focus grab (it takes the keyboard). OnDemand vs
  // Exclusive only decides whether the panel takes focus on open, and only on the
  // detached path of a compositor without focus-grab support; see
  // resolvePanelKeyboardPlan in panel_manager.cpp.
  [[nodiscard]] virtual LayerShellKeyboard keyboardMode() const { return LayerShellKeyboard::OnDemand; }
  // False: screenshots and shared screens leave the panel out.
  [[nodiscard]] virtual bool shownInCaptures() const { return true; }
  [[nodiscard]] virtual InputArea* initialFocusArea() const { return nullptr; }
  // Dynamic focus: consumed (returned once, then cleared) by PanelManager after
  // each update/layout pass. Lets content that arrives or changes after the
  // scene build request keyboard focus (e.g. a plugin input with focus = true).
  [[nodiscard]] virtual InputArea* takePendingFocusArea() { return nullptr; }
  // Panel placement policy. `Attached` anchors the panel surface to a suitable
  // bar edge; `Floating` opens detached and uses panelScreenPosition().
  [[nodiscard]] virtual PanelPlacement panelPlacement() const noexcept { return PanelPlacement::Floating; }
  // Screen position (one of kPanelPositions): pins a floating panel; aligns an attached
  // panel when it lies on the bar's edge. Plugin panels override; built-in panels resolve
  // through shell.panel.*_position in PanelManager.
  [[nodiscard]] virtual std::string panelScreenPosition() const { return "auto"; }
  [[nodiscard]] virtual bool panelOpenNearClick() const { return false; }
  // Opened from a button in the bar's centre lane, the panel centres on the bar instead of on that button.
  [[nodiscard]] virtual bool centersWithCenterLane() const { return false; }
  // For attached panels: which bar edge to attach to when more than one bar exists on
  // the target output. Returned value must outlive the call (use a string literal).
  [[nodiscard]] virtual std::string_view preferredAttachedBarPosition() const noexcept { return "top"; }
  // For attached panels: when true (default), the panel's background opacity tracks the
  // host bar's `backgroundOpacity` config and updates live. When false, the panel uses
  // attachedBackgroundOpacityOverride() instead — useful for panels whose contents need
  // a fixed alpha for legibility (e.g. wallpaper thumbnails).
  [[nodiscard]] virtual bool inheritsBarBackgroundOpacity() const noexcept { return true; }
  [[nodiscard]] virtual float attachedBackgroundOpacityOverride() const noexcept { return 1.0F; }
  [[nodiscard]] virtual bool wantsCloseAnimation() const noexcept { return true; }
  [[nodiscard]] virtual bool dismissOnOutsideClick() const { return true; }
  [[nodiscard]] virtual bool ignorePointerEvent() const { return false; }
  // Sees each pointer event on the panel surface before the scene does (`width` x `height` = the surface). True takes
  // the event and ends the scene's pointer capture (a drag leaving the panel became a system drag).
  [[nodiscard]] virtual bool interceptPointerEvent(const PointerEvent& event, float width, float height) {
    (void)event;
    (void)width;
    (void)height;
    return false;
  }
  // True to live in PersistentPanelHost instead of PanelManager's single active
  // slot: opening another panel leaves it on screen, and only an explicit toggle
  // or close dismisses it.
  [[nodiscard]] virtual bool isPersistent() const noexcept { return false; }

  [[nodiscard]] Node* root() const noexcept { return m_root ? m_root.get() : m_rootPtr; }
  [[nodiscard]] float contentScale() const noexcept { return m_contentScale; }
  [[nodiscard]] float panelCardOpacity() const noexcept { return m_panelCardOpacity; }

  void setContentScale(float scale) noexcept { m_contentScale = scale; }
  void setPendingOpenContext(std::string_view context, bool continuingPage = false) {
    m_pendingOpenContext = std::string(context);
    m_continuingPage = continuingPage;
  }
  [[nodiscard]] std::string_view pendingOpenContext() const noexcept { return m_pendingOpenContext; }
  [[nodiscard]] bool continuingPage() const noexcept { return m_continuingPage; }
  void setPanelCardOpacity(float opacity) noexcept {
    const float clamped = std::clamp(opacity, 0.0F, 1.0F);
    if (m_panelCardOpacity == clamped) {
      return;
    }
    m_panelCardOpacity = clamped;
    onPanelCardOpacityChanged(clamped);
  }

  std::unique_ptr<Node> releaseRoot() {
    m_rootPtr = m_root.get();
    return std::move(m_root);
  }

  virtual void setAnimationManager(AnimationManager* mgr) noexcept { m_animations = mgr; }

protected:
  [[nodiscard]] float scaled(float value) const noexcept { return value * m_contentScale; }
  void setRoot(std::unique_ptr<Node> root) { m_root = std::move(root); }
  void clearReleasedRoot() noexcept { m_rootPtr = nullptr; }
  virtual void onPanelCardOpacityChanged(float opacity) { (void)opacity; }
  virtual void doLayout(Renderer& renderer, float width, float height) = 0;
  virtual void doUpdate(Renderer& renderer) { (void)renderer; }

  float m_contentScale = 1.0F;
  float m_panelCardOpacity = 1.0F;
  std::string m_pendingOpenContext;
  bool m_continuingPage = false;
  AnimationManager* m_animations = nullptr;

private:
  std::source_location m_owner;
  std::unique_ptr<Node> m_root;
  Node* m_rootPtr = nullptr;
};
