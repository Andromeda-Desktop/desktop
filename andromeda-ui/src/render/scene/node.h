#pragma once

#include "render/core/damage_region.h"
#include "render/core/render_styles.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace desk::motion {
  struct SpringConfig;
}
struct Mat3;
class AnimationManager;
class Renderer;
class SelectPopupContext;

enum class NodeType : std::uint8_t {
  Base,
  Rect,
  Text,
  Image,
  Glyph,
  Spinner,
  CountdownRing,
  ScreenCorner,
  AudioSpectrum,
  FancyAudioVisualizer,
  Effect,
  Graph,
  TerminalGrid,
  ShaderScene,
  Wallpaper,
  TextureShader,
  Galaxy,
  LiveScene,
  LiveArt,
  RenderProxy,
  Fingerprint,
};

enum class NodeInvalidation : std::uint8_t {
  Paint,
  Layout,
};

struct LayoutSize {
  float width = 0.0F;
  float height = 0.0F;
};

struct LayoutRect {
  float x = 0.0F;
  float y = 0.0F;
  float width = 0.0F;
  float height = 0.0F;
};

struct HitTestOutset {
  float left = 0.0F;
  float top = 0.0F;
  float right = 0.0F;
  float bottom = 0.0F;
};

struct LayoutConstraints {
  float minWidth = 0.0F;
  float minHeight = 0.0F;
  float maxWidth = 0.0F;
  float maxHeight = 0.0F;
  bool hasMaxWidth = false;
  bool hasMaxHeight = false;

  static LayoutConstraints unconstrained() noexcept;
  static LayoutConstraints available(float width, float height) noexcept;
  static LayoutConstraints exact(float width, float height) noexcept;

  void setMaxWidth(float width) noexcept;
  void setMaxHeight(float height) noexcept;
  void setExactWidth(float width) noexcept;
  void setExactHeight(float height) noexcept;

  [[nodiscard]] bool hasExactWidth() const noexcept;
  [[nodiscard]] bool hasExactHeight() const noexcept;
  [[nodiscard]] float constrainWidth(float width) const noexcept;
  [[nodiscard]] float constrainHeight(float height) const noexcept;
  [[nodiscard]] LayoutSize constrain(LayoutSize size) const noexcept;
};

struct Accessible;

// The palette a subtree resolves colour roles from. Scheme: the light or dark scheme. Dark: the dark palette in either
// scheme (white ink on glass).
enum class PaletteTone : std::uint8_t { Scheme, Dark, Light };

class Node {
public:
  explicit Node(NodeType type = NodeType::Base);
  virtual ~Node();

  Node(const Node&) = delete;
  Node& operator=(const Node&) = delete;

  [[nodiscard]] NodeType type() const noexcept { return m_type; }

  [[nodiscard]] float x() const noexcept { return m_x; }
  [[nodiscard]] float y() const noexcept { return m_y; }
  [[nodiscard]] float translationX() const noexcept { return m_translateX; }
  [[nodiscard]] float translationY() const noexcept { return m_translateY; }
  [[nodiscard]] float width() const noexcept { return m_width; }
  [[nodiscard]] float height() const noexcept { return m_height; }
  [[nodiscard]] float rotation() const noexcept { return m_rotation; }
  [[nodiscard]] float scale() const noexcept { return m_scaleX; }
  [[nodiscard]] float scaleX() const noexcept { return m_scaleX; }
  [[nodiscard]] float scaleY() const noexcept { return m_scaleY; }
  [[nodiscard]] float opacity() const noexcept { return m_opacity; }
  [[nodiscard]] float flexGrow() const noexcept { return m_flexGrow; }
  // Share of a row overflow this child gives up, weighted by its natural size (CSS flex-shrink); 0 keeps it.
  [[nodiscard]] float flexShrink() const noexcept { return m_flexShrink; }
  [[nodiscard]] bool visible() const noexcept { return m_visible; }
  [[nodiscard]] bool participatesInLayout() const noexcept { return m_participatesInLayout; }
  // A platform render target can paint this subtree while its layout, input and accessibility stay here.
  void setPaintDelegated(bool delegated) {
    if (m_paintDelegated != delegated) {
      m_paintDelegated = delegated;
      markPaintDirty();
    }
  }
  [[nodiscard]] bool paintDelegated() const noexcept { return m_paintDelegated; }
  [[nodiscard]] bool paintDirty() const noexcept { return m_paintDirty; }
  [[nodiscard]] bool layoutDirty() const noexcept { return m_layoutDirty; }
  [[nodiscard]] bool clipChildren() const noexcept { return m_clip.has_value(); }
  [[nodiscard]] const std::optional<Radii>& childClip() const noexcept { return m_clip; }
  [[nodiscard]] bool paintContained() const noexcept { return m_paintContained; }
  [[nodiscard]] float edgeFadeStart() const noexcept { return m_edgeFadeStart; }
  [[nodiscard]] float edgeFadeEnd() const noexcept { return m_edgeFadeEnd; }
  [[nodiscard]] bool edgeFadeHorizontal() const noexcept { return m_edgeFadeHorizontal; }
  [[nodiscard]] bool fadesChildren() const noexcept { return clipChildren() && (m_edgeFadeStart > 0.0F || m_edgeFadeEnd > 0.0F); }
  [[nodiscard]] bool hitTestVisible() const noexcept { return m_hitTestVisible; }
  [[nodiscard]] HitTestOutset hitTestOutset() const noexcept { return m_hitTestOutset; }
  [[nodiscard]] bool sizeAssignedByLayout() const noexcept { return m_sizeAssignedByLayout; }
  [[nodiscard]] bool arrangingByLayout() const noexcept { return m_arranging; }
  [[nodiscard]] float transformOriginX() const noexcept {
    return m_hasTransformOrigin ? m_transformOriginX : m_width * 0.5F;
  }
  [[nodiscard]] float transformOriginY() const noexcept {
    return m_hasTransformOrigin ? m_transformOriginY : m_height * 0.5F;
  }
  [[nodiscard]] std::int32_t zIndex() const noexcept { return m_zIndex; }
  [[nodiscard]] Node* parent() const noexcept { return m_parent; }
  [[nodiscard]] const std::vector<std::unique_ptr<Node>>& children() const noexcept { return m_children; }
  // Children by z-index, stable in storage order; rebuilt only after a child list or child z-index change.
  [[nodiscard]] const std::vector<Node*>& childrenInPaintOrder() const;
  // True while this node waits for content it will draw soon (an image decode); the first frame of its surface waits.
  [[nodiscard]] virtual bool hasPendingContent() const { return false; }
  // What assistive technology sees for this node; null = not exposed (children join the nearest exposed ancestor).
  void setAccessible(const Accessible& accessible);
  [[nodiscard]] const Accessible* accessible() const noexcept { return m_accessible.get(); }
  // Creates the record on first use; controls update name, value and state through it.
  Accessible& accessibleState();
  // Moves on every scene change assistive technology reads: structure, records, focus, showing, position, size.
  // Paint-only changes (content, transforms, opacity above zero) leave it.
  [[nodiscard]] static std::uint64_t accessibleGeneration() noexcept;
  static void bumpAccessibleGeneration() noexcept;

  void setPosition(float x, float y);
  // An offset on top of the position that layout never writes: motion a mid-animation layout pass must not undo.
  void setTranslation(float x, float y);
  virtual void setSize(float width, float height);
  void setFrameSize(float width, float height);
  void setRotation(float radians);
  void setScale(float scale);
  void setScale(float scaleX, float scaleY);
  void setTransformOrigin(float x, float y);
  void setOpacity(float opacity);
  // A motion carries or grows it with all that is in it: drawn where it is, to a part of a pixel, so it glides and does
  // not step.
  void setSliding(bool sliding);
  // It or something it is in.
  [[nodiscard]] bool sliding() const noexcept;
  void setFlexGrow(float grow);
  void setFlexShrink(float shrink);
  void setVisible(bool visible);
  void setParticipatesInLayout(bool participatesInLayout);
  void setClipChildren(bool clipChildren);
  // Clips children to this node's box with rounded corners (turns clipping on).
  void setClipRadii(const Radii& radii);
  // Moves the sides of the clip out (negative: in) by this many local px while the box is not the size on screen.
  // Rounded corners stay on the box, and so does their clip.
  void setClipOutset(float left, float right, float bottom, float top = 0.0F);
  // Where a clipping node clips its children, for this world transform of the node.
  [[nodiscard]] DamageRect clipBounds(const Mat3& world) const;
  // Promises that every node in this subtree paints within its own bounds (plus a small slack).
  // Lets the renderer skip subtrees entirely outside the active clip.
  void setPaintContained(bool paintContained);
  // Children of a clipping node fade to clear over this many local px at the top and bottom edges of its clip, or at the
  // left and right ones (0 = hard edge).
  void setEdgeFade(float start, float end, bool horizontal = false);
  void setHitTestVisible(bool hitTestVisible);
  void setHitTestOutset(const HitTestOutset& outset);
  void setZIndex(std::int32_t zIndex);
  void setExcludeSubtreeFromTabOrder(bool exclude) noexcept;
  // Marks this node's box as its own compositor glass shape with this corner radius; the surface host draws it.
  void setGlassPiece(std::optional<float> radius) noexcept { m_glassPiece = radius; }
  [[nodiscard]] std::optional<float> glassPiece() const noexcept { return m_glassPiece; }
  // nullopt inherits the parent's tone; a root without one uses Scheme. A change re-resolves the subtree's colours.
  void setPaletteTone(std::optional<PaletteTone> tone);
  [[nodiscard]] PaletteTone paletteTone() const noexcept;
  // Sets the tone and cross-fades the subtree's colours from the old tone over `spring`; snaps without an
  // AnimationManager. setPaletteTone() ends a running fade.
  void fadePaletteTone(PaletteTone tone, const desk::motion::SpringConfig& spring);
  struct PaletteToneFade {
    PaletteTone from;
    float progress; // 0 = from, 1 = paletteTone()
    std::uint32_t id;
  };
  // The running fade of the node that decides paletteTone(); nullopt when settled.
  [[nodiscard]] std::optional<PaletteToneFade> paletteToneFade() const noexcept;
  // 0..1, how far label_2 and label_3 rise to the legible ink over dense glass (glass::kLegibleInk2/3); nullopt
  // inherits the parent's lift. A subtree with a lift is on glass; with none inkLift() is nullopt. A change re-resolves
  // the subtree's colours.
  void setInkLift(std::optional<float> lift);
  [[nodiscard]] std::optional<float> inkLift() const noexcept;
  [[nodiscard]] bool excludeSubtreeFromTabOrder() const noexcept { return m_excludeSubtreeFromTabOrder; }

  virtual Node* addChild(std::unique_ptr<Node> child);
  // Insert at a specific vector position to control Flex layout order (not rendering order — use zIndex for that).
  virtual Node* insertChildAt(std::size_t index, std::unique_ptr<Node> child);
  virtual std::unique_ptr<Node> removeChild(Node* child);
  // Changes the order for Tab and the screen reader, and lays out nothing: for children placed by their owner.
  void moveChildToEnd(Node* child);
  // The keyboard moved the focus to `focused`, somewhere under this node: a view that scrolls brings it into view.
  virtual void keyboardFocusEntered(const Node& /*focused*/) {}

  virtual void setAnimationManager(AnimationManager* mgr);
  [[nodiscard]] AnimationManager* animationManager() const noexcept { return m_animationManager; }
  void setPopupContext(SelectPopupContext* ctx);
  [[nodiscard]] SelectPopupContext* popupContext() const noexcept { return m_popupContext; }
  void setInvalidationCallback(std::function<void(NodeInvalidation)> callback);
  void layout(Renderer& renderer);
  // Within one layout pass (the outermost layout, measure or arrange call), a repeated measure with the same
  // constraints returns the earlier result, until markLayoutDirty or a size change on the node or a descendant.
  [[nodiscard]] LayoutSize measure(Renderer& renderer, const LayoutConstraints& constraints);
  void arrange(Renderer& renderer, const LayoutRect& rect);
  // Tests compare layouts with and without the measure results of a pass.
  static void setMeasureReuse(bool enabled) noexcept;
  // Drops the measure results of this node and its ancestors. Call it when a measure input changes without
  // markLayoutDirty or a size change, also an input outside the subtree (a parent's direction).
  void dropMeasures() noexcept;
  void invalidateGpuResources(Renderer& renderer, std::uint64_t generation);
  // Rebinds retained Renderer pointers across the whole subtree to a stable
  // view, unconditionally (visibility- and override-proof, unlike layout).
  // Hosts that measured a retained tree with a transient fixed-scale renderer
  // call this with the surface's stable renderer before the transient dies.
  void rebindRenderer(Renderer& renderer);
  [[nodiscard]] std::uint64_t gpuResourceGeneration() const noexcept { return m_gpuResourceGeneration; }
  [[nodiscard]] bool containsScenePoint(float sceneX, float sceneY) const;

  void setUserData(void* data) noexcept { m_userData = data; }
  [[nodiscard]] void* userData() const noexcept { return m_userData; }

  static Node* hitTest(Node* root, float x, float y);
  // Hit-test layout content only. Unlike hitTest(), descendants cannot receive
  // hits outside any ancestor's bounds; overlays/popovers should keep using
  // the overflow-aware default path.
  static Node* hitTestStrict(Node* root, float x, float y);
  static void absolutePosition(const Node* node, float& outX, float& outY);
  static void mapToScene(const Node* node, float localX, float localY, float& outSceneX, float& outSceneY);
  static bool mapFromScene(const Node* node, float sceneX, float sceneY, float& outLocalX, float& outLocalY);
  // Parent-space transform: position, then rotation and scale about the transform origin.
  [[nodiscard]] Mat3 localTransform() const;
  static void transformedBounds(const Node* node, float& outLeft, float& outTop, float& outRight, float& outBottom);
  static void transformedBounds(
      const Node* node, const Mat3& world, float& outLeft, float& outTop, float& outRight, float& outBottom
  );

  void markPaintDirty();
  // Only `local` (node coordinates) changed; a whole-node markPaintDirty in the same frame wins.
  void markPaintDirty(const DamageRect& local);
  void markLayoutDirty();
  // Lays out only this node at the next frame, after the update and root layout: for content that follows a scroll
  // offset while the node's own size and its parent stay the same.
  void markLocalLayoutDirty();
  // While set, what changes inside this node lays out this node alone: for new content that leaves its size as it is.
  void setLaysOutAlone(bool alone) noexcept { m_laysOutAlone = alone; }
  [[nodiscard]] bool localLayoutPending() const noexcept { return m_localLayoutInSubtree; }
  void layoutLocalPending(Renderer& renderer);
  void clearDirty();
  // After a finished layout pass: a later markLayoutDirty in the subtree reaches the root (or its local layout
  // boundary) again, even when the frame that follows is held.
  void clearLayoutDirty();

  // Damage tracking, driven by RenderContext: the node's own pixels changed since the last frame.
  [[nodiscard]] bool selfPaintDirty() const noexcept { return m_selfPaintDirty; }
  // Node-local rects from markPaintDirty(rect) since the last frame; null or empty when none.
  [[nodiscard]] const DamageRegion* partialDamage() const noexcept { return m_partialDamage.get(); }
  // World bounds (logical, with paint overflow) the node covered in the last frame; nullopt when it drew nothing.
  [[nodiscard]] const std::optional<DamageRect>& paintedBounds() const noexcept { return m_paintedBounds; }
  void setPaintedBounds(const std::optional<DamageRect>& bounds) noexcept { m_paintedBounds = bounds; }
  // A clipping node's clip rect in surface coordinates at the last damage pass: the area its children's pixels can be in.
  [[nodiscard]] const std::optional<DamageRect>& paintedClip() const noexcept { return m_paintedClip; }
  void setPaintedClip(const std::optional<DamageRect>& clip) noexcept { m_paintedClip = clip; }
  // Surface area that holds every descendant's pixels while their painted bounds and clips may be stale: a moved
  // node under a clip (scrolled content) records this instead of walking its subtree each frame.
  [[nodiscard]] const std::optional<DamageRect>& childArea() const noexcept { return m_childArea; }
  void setChildArea(const std::optional<DamageRect>& area) noexcept { m_childArea = area; }
  // A damage pass reached this node while visible: it or a descendant may hold painted bounds or a painted clip.
  void markPaintedSubtree() noexcept { m_paintedSubtree = true; }
  // Adds the painted bounds of `subtree` to `out` and forgets them.
  static void takePaintedBounds(Node* subtree, DamageRegion& out);
  // Root only: bounds of subtrees removed since the last frame.
  [[nodiscard]] DamageRegion takePendingDamage();

protected:
  virtual void doLayout(Renderer& renderer);
  virtual LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints);
  virtual void doArrange(Renderer& renderer, const LayoutRect& rect);
  virtual void doInvalidateGpuResources(Renderer& renderer);
  // Refreshes any Renderer pointer this node retains; no layout side effects.
  virtual void doRebindRenderer(Renderer& renderer) { (void)renderer; }
  [[nodiscard]] virtual bool containsLocalPoint(float localX, float localY, bool includeHitOutset) const;
  // The effective palette tone changed: re-resolve colour roles.
  virtual void onPaletteToneChanged() {}

private:
  static bool
  pointInsideNode(const Node* node, float sceneX, float sceneY, float& localX, float& localY, bool includeHitOutset);
  static Node* hitTestImpl(Node* node, float px, float py, bool allowOverflow, const Mat3& parentTransform);
  NodeType m_type;
  float m_x = 0.0F;
  float m_y = 0.0F;
  float m_translateX = 0.0F;
  float m_translateY = 0.0F;
  float m_width = 0.0F;
  float m_height = 0.0F;
  float m_rotation = 0.0F;
  float m_scaleX = 1.0F;
  float m_scaleY = 1.0F;
  float m_transformOriginX = 0.0F;
  float m_transformOriginY = 0.0F;
  bool m_hasTransformOrigin = false;
  float m_opacity = 1.0F;
  float m_flexGrow = 0.0F;
  float m_flexShrink = 0.0F;
  bool m_visible = true;
  bool m_sliding = false;
  bool m_participatesInLayout = true;
  bool m_laysOutAlone = false;
  bool m_paintDelegated = false;
  bool m_paintDirty = true;
  bool m_layoutDirty = true;
  bool m_localLayoutDirty = false;     // this node waits for a local layout
  bool m_localLayoutInSubtree = false; // this node or a descendant waits for one
  bool m_selfPaintDirty = true;
  std::optional<DamageRect> m_paintedBounds;
  std::optional<DamageRect> m_paintedClip;
  std::optional<DamageRect> m_childArea;
  bool m_paintedSubtree = false; // false: no painted bounds or clip anywhere in the subtree, so takePaintedBounds stops
  std::unique_ptr<DamageRegion> m_pendingDamage;
  std::unique_ptr<DamageRegion> m_partialDamage;
  std::optional<float> m_glassPiece;
  std::optional<Radii> m_clip; // children clip to this node's box with these corner radii; nullopt = no clip
  float m_clipOutLeft = 0.0F;
  float m_clipOutRight = 0.0F;
  float m_clipOutBottom = 0.0F;
  float m_clipOutTop = 0.0F;
  bool m_paintContained = false;
  bool m_edgeFadeHorizontal = false;
  float m_edgeFadeStart = 0.0F;
  float m_edgeFadeEnd = 0.0F;
  bool m_excludeSubtreeFromTabOrder = false;
  bool m_hitTestVisible = true;
  HitTestOutset m_hitTestOutset{};
  bool m_sizeAssignedByLayout = false;
  bool m_arranging = false;
  struct MeasureResult {
    std::uint64_t pass = 0;
    LayoutConstraints constraints;
    bool arranging = false;
    bool assignedBefore = false;
    // doMeasure can clear m_sizeAssignedByLayout (Flex::measureByLayout); a reuse applies the same result.
    bool assignedAfter = false;
    LayoutSize size;
  };
  std::array<std::optional<MeasureResult>, 2> m_measured{};
  std::uint8_t m_measuredNext = 0;
  std::uint32_t m_measureDrops = 0;
  std::uint64_t m_gpuResourceGeneration = 0;
  std::int32_t m_zIndex = 0;
  void* m_userData = nullptr;
  AnimationManager* m_animationManager = nullptr;
  SelectPopupContext* m_popupContext = nullptr;
  std::function<void(NodeInvalidation)> m_invalidationCallback;
  Node* m_parent = nullptr;
  std::vector<std::unique_ptr<Node>> m_children;
  mutable std::vector<Node*> m_paintOrder;
  mutable bool m_paintOrderValid = false;
  std::unique_ptr<Accessible> m_accessible;
  std::optional<PaletteTone> m_paletteTone;
  std::optional<PaletteToneFade> m_paletteToneFade;
  std::optional<float> m_inkLift;
  // The inherited tone this subtree last resolved with while detached (the default, or the value at removeChild);
  // attachChild re-resolves when the new parent's differs. Empty: parts of it resolved with different tones.
  std::optional<PaletteTone> m_detachedTone = PaletteTone{};

  void propagatePaintDirty();
  void propagateLayoutDirty();
  void notifyInvalidated(NodeInvalidation invalidation);
  void attachChild(Node* child);
  void notifyPaletteTone();
  void notifyInkLift();
};

// Paints an existing retained subtree a second time at this node's transform.
// Used for transient overlays such as drag previews without cloning controls or
// moving the live input/layout subtree.
class RenderProxyNode final : public Node {
public:
  explicit RenderProxyNode(const Node* source = nullptr) : Node(NodeType::RenderProxy), m_source(source) {
    setParticipatesInLayout(false);
    setHitTestVisible(false);
  }

  void setSource(const Node* source) noexcept { m_source = source; }
  [[nodiscard]] const Node* source() const noexcept { return m_source; }

private:
  const Node* m_source = nullptr;
};
