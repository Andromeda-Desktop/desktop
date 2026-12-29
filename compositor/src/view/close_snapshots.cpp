#include "view/close_snapshots.h"

#include "core/animation.h"
#include "core/animation_loop.h"
#include "core/color.h"
#include "design_tokens.h"
#include "output/output.h"
#include "scene/border_ring.h"
#include "scene/effect_draw.h"
#include "scene/effect_registry.h"
#include "settings/animation_settings.h"
#include "settings/effects.h"
#include "wlr.h"

extern "C" {
#include <andromedafx/render/effect.h>
}

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

namespace andromeda {

  namespace {
    // Longest a held snapshot stays: a safety net well past the reflow's own wait for its clients (kRedrawWaitMs),
    // which releases it before then.
    constexpr double kMaxHoldMs = 1000.0;
  } // namespace

  // A fading copy of a closed window's scene tree. Owns that tree and destroys it once the fade completes.
  class CloseSnapshots::Snapshot : public Animatable {
  public:
    Snapshot(
        AnimationLoop& loop, EffectRegistry& effects, CloseSnapshotId id, Output* output, wlr_scene_tree* tree,
        wlr_scene_tree* content, std::vector<BorderSnapshot> borders, const wlr_box& box, int durationMs,
        const AnimationCurve& curve, std::string_view style, double scale, AnimationEvent event, ShadowSnapshot shadow,
        int topExtension, bool held
    );
    ~Snapshot() override;

    [[nodiscard]] CloseSnapshotId id() const { return m_id; }
    void hold() { m_hold = Hold::Armed; }
    void release() { m_hold = Hold::None; }
    // Ends the snapshot: hidden and moved under `parking`, so its owner's tree can go. It is reaped as a settled one.
    void drop(wlr_scene_tree* parking);
    // Minimize: move and scale into the dock icon box on spring.close, and fade once most of the way is done
    // (rulebook P16 Return).
    void setTarget(const wlr_box& box, const std::array<double, 4>& speed);
    // What it shows and hides it for good; nullopt when it already ended.
    [[nodiscard]] std::optional<WindowMotion> take();
    // Place the captured box at a canvas origin in output-root coordinates, or hide it while its workspace is not
    // showing.
    void present(int canvasX, int canvasY, bool visible);

    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override {
      return m_hold != Hold::None || m_alpha.animating() || m_slide.animating() || m_travel.animating();
    }
    [[nodiscard]] bool animatesOn(const Output* output) const override { return m_output == output; }

  private:
    void end();
    void applyPresentation();
    [[nodiscard]] bool targeted() const;
    // The target, or the box the close style shrinks to, in the tree's parent coordinates.
    [[nodiscard]] wlr_box endBox() const;
    void applyShrink(int width, int height);
    void applyFade();

    AnimationLoop& m_loop;
    EffectRegistry& m_effects;
    CloseSnapshotId m_id = kInvalidCloseSnapshot;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_tree* m_content = nullptr;
    Output* m_output = nullptr;
    AnimatedValue m_alpha;
    AnimationEvent m_event = AnimationEvent::WindowsOut;
    // Slide style: vertical offset of the whole snapshot, 0 to 80.
    AnimatedValue m_slide;
    wlr_box m_captured{};
    int m_canvasX = 0;
    int m_canvasY = 0;
    bool m_visible = true;
    // popin/zoom end scale; 1.0 = no shrink.
    double m_shrinkTo = 1.0;
    // Minimize: the dock icon box in layout coordinates the snapshot moves and scales into.
    std::optional<wlr_box> m_target;
    // Progress from the captured box to m_target.
    AnimatedValue m_travel;
    wlr_box m_shown{}; // the box last presented, in the tree's parent coordinates
    bool m_taken = false;
    // Each copied buffer with its captured opacity, position and size relative to the content tree.
    struct Buffer {
      wlr_scene_buffer* node = nullptr;
      float baseOpacity = 1.0F;
      int x = 0;
      int y = 0;
      int width = 0;
      int height = 0;
      wlr_box fill{};
    };
    std::vector<Buffer> m_buffers;
    struct Rect {
      wlr_scene_rect* node = nullptr;
      std::array<float, 4> color{};
      wlr_box box{};
      int radius = 0;
    };
    std::vector<Rect> m_rects;
    struct Blur {
      wlr_scene_blur* node = nullptr;
      float baseAlpha = 1.0F;
      wlr_box box{};
      std::array<int, 4> radii{};
    };
    std::vector<Blur> m_blurs;
    int m_topExtension = 0;
    // A held snapshot stays as captured until released, or until kMaxHoldMs after its first tick (Timing).
    enum class Hold : uint8_t { None, Armed, Timing };
    Hold m_hold = Hold::None;
    double m_heldSinceMsec = 0.0;
    std::vector<BorderSnapshot> m_borders;
    ShadowSnapshot m_shadow;
    bool m_retainedPersistent = false;
    bool m_retainedInPlace = false;
    bool m_retainedLight = false;
    // One buffer and nothing it does not cover: the built-in fade runs per buffer, without an offscreen capture.
    bool m_perBufferFade = false;
    int m_shadowWidth = 0;
    int m_shadowHeight = 0;
    wlr_box m_shadowHole{};
  };

  CloseSnapshots::Snapshot::Snapshot(
      AnimationLoop& loop, EffectRegistry& effects, CloseSnapshotId id, Output* output, wlr_scene_tree* tree,
      wlr_scene_tree* content, std::vector<BorderSnapshot> borders, const wlr_box& box, int durationMs,
      const AnimationCurve& curve, std::string_view style, double scale, AnimationEvent event, ShadowSnapshot shadow,
      int topExtension, bool held
  )
      : m_loop(loop), m_effects(effects), m_id(id), m_tree(tree), m_content(content != nullptr ? content : tree),
        m_output(output), m_captured(box), m_canvasX(tree->node.x), m_canvasY(tree->node.y),
        m_borders(std::move(borders)), m_shadow(shadow) {
    m_loop.add(*this);
    m_shown = {m_canvasX, m_canvasY, box.width, box.height};
    m_topExtension = topExtension;
    m_event = event;
    const fx_effect_requirements requirements = wlr_scene_node_effect_requirements(&tree->node);
    m_retainedPersistent = requirements.persistent;
    m_retainedInPlace = requirements.in_place;
    m_retainedLight = requirements.light;
    m_effects.retainRequirements(requirements);
    if (m_shadow.node != nullptr) {
      m_shadowWidth = m_shadow.node->width;
      m_shadowHeight = m_shadow.node->height;
      m_shadowHole = m_shadow.node->clipped_region.area;
    }
    if (m_content != nullptr && box.width > 0 && box.height > 0) {
      const wlr_box clip{.x = 0, .y = 0, .width = box.width, .height = box.height};
      wlr_scene_tree_set_clip(m_content, &clip);
    }
    struct CaptureCtx {
      std::vector<Buffer>* buffers;
    } ctx{&m_buffers};
    wlr_scene_node_for_each_buffer(
        &m_tree->node,
        [](wlr_scene_buffer* buffer, int, int, void* data) {
          auto& ctx = *static_cast<CaptureCtx*>(data);
          int width = buffer->dst_width;
          int height = buffer->dst_height;
          if (width <= 0 || height <= 0) {
            width = buffer->buffer != nullptr ? buffer->buffer->width : 0;
            height = buffer->buffer != nullptr ? buffer->buffer->height : 0;
          }
          ctx.buffers->push_back({
              .node = buffer,
              .baseOpacity = buffer->opacity,
              .x = buffer->node.x,
              .y = buffer->node.y,
              .width = width,
              .height = height,
              .fill = buffer->fill_box,
          });
        },
        &ctx
    );
    const auto captureNodes = [&](auto&& visit, wlr_scene_tree* tree) -> void {
      wlr_scene_node* node;
      wl_list_for_each(node, &tree->children, link) {
        if (node->type == WLR_SCENE_NODE_TREE) {
          visit(visit, wlr_scene_tree_from_node(node));
        } else if (node->type == WLR_SCENE_NODE_RECT) {
          auto* rect = wlr_scene_rect_from_node(node);
          m_rects.push_back(
              {rect,
               {rect->color[0], rect->color[1], rect->color[2], rect->color[3]},
               {node->x, node->y, rect->width, rect->height},
               rect->corners.top_left}
          );
        } else if (node->type == WLR_SCENE_NODE_BLUR) {
          auto* blur = wlr_scene_blur_from_node(node);
          m_blurs.push_back({
              blur,
              blur->alpha,
              {node->x, node->y, blur->width, blur->height},
              {blur->corners.top_left, blur->corners.top_right, blur->corners.bottom_right, blur->corners.bottom_left},
          });
        }
      }
    };
    captureNodes(captureNodes, m_tree);
    // The capture only matters where snapshot nodes overlap: with one buffer whose opaque region hides every rect
    // (a fullscreen backdrop), fading the buffer alone gives the same pixels for one pass instead of two.
    m_perBufferFade = m_buffers.size() == 1
        && !requirements.persistent
        && !requirements.in_place
        && !requirements.light
        && m_effects.animationEffect(event) == nullptr
        && std::ranges::all_of(m_rects, [&](const Rect& rect) {
             int bx = 0, by = 0, rx = 0, ry = 0;
             wlr_scene_node_coords(&m_buffers.front().node->node, &bx, &by);
             wlr_scene_node_coords(&rect.node->node, &rx, &ry);
             const pixman_box32_t covered{rx - bx, ry - by, rx - bx + rect.box.width, ry - by + rect.box.height};
             return pixman_region32_contains_rectangle(&m_buffers.front().node->opaque_region, &covered)
                 == PIXMAN_REGION_IN;
           });
    if (m_perBufferFade) {
      for (const Rect& rect : m_rects) {
        wlr_scene_node_set_enabled(&rect.node->node, false);
      }
    }
    m_alpha.snap(1.0);
    if (held) {
      m_hold = Hold::Armed;
      return;
    }
    m_alpha.retarget(0.0, durationMs, curve);

    if (m_effects.animationEffect(event) == nullptr) {
      if (style == "slide") {
        m_slide.snap(0.0);
        m_slide.retarget(80.0, durationMs, curve);
      } else if (style == "zoom") {
        m_shrinkTo = 0.5;
      } else if (style == "popin") {
        m_shrinkTo = std::clamp(scale, 0.1, 1.0);
      }
    }
  }

  CloseSnapshots::Snapshot::~Snapshot() {
    m_loop.remove(*this);
    if (m_shadow.tree != nullptr) {
      wlr_scene_node_destroy(&m_shadow.tree->node);
    }
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
    }
    m_effects.releaseRequirements(
        {.persistent = m_retainedPersistent, .in_place = m_retainedInPlace, .light = m_retainedLight}
    );
  }

  void CloseSnapshots::Snapshot::applyShrink(int width, int height) {
    // Every border in a snapshot comes from one window, so the first one carries its ring.
    const BorderSnapshot captured = m_borders.empty() ? BorderSnapshot{} : m_borders.front();
    // Once the box is thinner than its own ring, shrink the ring with it so the decorated geometry collapses
    // continuously instead of disappearing in one frame.
    const int fullExtent = captured.innerWidth + captured.outerWidth;
    const double ringScale =
        fullExtent > 0 ? std::clamp(static_cast<double>(std::min(width, height)) / (2 * fullExtent), 0.0, 1.0) : 1.0;
    const int innerWidth = static_cast<int>(std::lround(captured.innerWidth * ringScale));
    const int outerWidth = static_cast<int>(std::lround(captured.outerWidth * ringScale));
    const int radius = static_cast<int>(std::lround(captured.cornerRadius * ringScale));
    const int padding = static_cast<int>(std::lround(captured.padding * ringScale));
    const int top = m_captured.height > 0
        ? static_cast<int>(std::lround(static_cast<double>(m_topExtension) * height / m_captured.height))
        : 0;
    BorderRing ring = makeBorderRing(width, height + top, radius, innerWidth, outerWidth, padding);
    ring.box.y -= top;
    const bool ringVisible = innerWidth + outerWidth > 0;
    wlr_box treeClip = m_borders.empty() || !ringVisible ? wlr_box{0, -top, width, height + top} : ring.box;
    // A frozen drag deformation draws past the box by its slot's expand.
    const int expand = wlr_scene_node_animation_expand(&m_tree->node);
    treeClip = {treeClip.x - expand, treeClip.y - expand, treeClip.width + 2 * expand, treeClip.height + 2 * expand};
    wlr_scene_tree_set_clip(m_tree, &treeClip);

    if (m_content != nullptr && m_captured.width > 0 && m_captured.height > 0) {
      // Scale the frozen buffers into the shrinking box just like a live view's presented resize. The windows_out
      // AnimatedValue remains the sole lifecycle clock.
      const double scaleX = static_cast<double>(width) / m_captured.width;
      const double scaleY = static_cast<double>(height) / m_captured.height;
      for (const Buffer& buffer : m_buffers) {
        wlr_scene_node_set_position(
            &buffer.node->node, static_cast<int>(std::lround(buffer.x * scaleX)),
            static_cast<int>(std::lround(buffer.y * scaleY))
        );
        wlr_scene_buffer_set_dest_size(
            buffer.node, std::max(1, static_cast<int>(std::lround(buffer.width * scaleX))),
            std::max(1, static_cast<int>(std::lround(buffer.height * scaleY)))
        );
        if (!wlr_box_empty(&buffer.fill)) {
          const wlr_box fill{
              static_cast<int>(std::lround(buffer.fill.x * scaleX)),
              static_cast<int>(std::lround(buffer.fill.y * scaleY)),
              std::max(1, static_cast<int>(std::lround(buffer.fill.width * scaleX))),
              std::max(1, static_cast<int>(std::lround(buffer.fill.height * scaleY))),
          };
          wlr_scene_buffer_set_fill_box(buffer.node, &fill);
        }
      }
      for (const Rect& rect : m_rects) {
        wlr_scene_node_set_position(
            &rect.node->node, static_cast<int>(std::lround(rect.box.x * scaleX)),
            static_cast<int>(std::lround(rect.box.y * scaleY))
        );
        wlr_scene_rect_set_size(
            rect.node, std::max(1, static_cast<int>(std::lround(rect.box.width * scaleX))),
            std::max(1, static_cast<int>(std::lround(rect.box.height * scaleY)))
        );
        const int r = static_cast<int>(std::lround(rect.radius * std::min(scaleX, scaleY)));
        const bool background = rect.box.y == -m_topExtension && rect.box.width == m_captured.width;
        wlr_scene_rect_set_corner_radii(rect.node, background ? corner_radii_new(r, r, 0, 0) : corner_radii_all(r));
      }
      for (const Blur& blur : m_blurs) {
        wlr_scene_node_set_position(
            &blur.node->node, static_cast<int>(std::lround(blur.box.x * scaleX)),
            static_cast<int>(std::lround(blur.box.y * scaleY))
        );
        wlr_scene_blur_set_size(
            blur.node, std::max(1, static_cast<int>(std::lround(blur.box.width * scaleX))),
            std::max(1, static_cast<int>(std::lround(blur.box.height * scaleY)))
        );
        const auto radius = [&](size_t corner) {
          return static_cast<int>(std::lround(blur.radii[corner] * std::min(scaleX, scaleY)));
        };
        wlr_scene_blur_set_corner_radii(blur.node, corner_radii_new(radius(0), radius(1), radius(2), radius(3)));
      }
      if (m_content != m_tree) {
        const wlr_box contentClip{0, 0, width, height};
        wlr_scene_tree_set_clip(m_content, &contentClip);
      }
    }

    for (auto& border : m_borders) {
      wlr_scene_node_set_enabled(&border.node->node, ringVisible);
      applyBorderGeometry(border.node, ring, innerWidth, outerWidth);
    }
    if (m_shadow.node != nullptr) {
      const int dw = width - m_captured.width;
      const int dh = height - m_captured.height;
      wlr_scene_tree_set_clip(m_shadow.tree, nullptr);
      wlr_scene_shadow_set_size(m_shadow.node, std::max(0, m_shadowWidth + dw), std::max(0, m_shadowHeight + dh));
      clipped_region shadowClip = m_shadow.node->clipped_region;
      shadowClip.area = {
          m_shadowHole.x,
          m_shadowHole.y,
          std::max(0, m_shadowHole.width + dw),
          std::max(0, m_shadowHole.height + dh),
      };
      wlr_scene_shadow_set_clipped_region(m_shadow.node, shadowClip);
    }
  }

  bool CloseSnapshots::Snapshot::targeted() const {
    return m_target.has_value() && m_captured.width > 0 && m_captured.height > 0 && m_tree->node.parent != nullptr;
  }

  wlr_box CloseSnapshots::Snapshot::endBox() const {
    if (targeted()) {
      int parentX = 0;
      int parentY = 0;
      wlr_scene_node_coords(&m_tree->node.parent->node, &parentX, &parentY);
      return {m_target->x - parentX, m_target->y - parentY, m_target->width, m_target->height};
    }
    const int width = static_cast<int>(std::lround(m_captured.width * m_shrinkTo));
    const int height = static_cast<int>(std::lround(m_captured.height * m_shrinkTo));
    return {
        m_canvasX + (m_captured.width - width) / 2, m_canvasY + (m_captured.height - height) / 2, width, height
    };
  }

  void CloseSnapshots::Snapshot::applyPresentation() {
    if (m_taken) {
      return;
    }
    if (!m_visible) {
      // An empty output clip keeps a custom shader's feedback history alive without compositing; a plain snapshot is
      // disabled.
      constexpr wlr_box kEmpty{0, 0, 0, 0};
      const bool animated = wlr_scene_node_set_animation_output_clip(&m_tree->node, &kEmpty);
      wlr_scene_node_set_enabled(&m_tree->node, animated);
      if (m_shadow.tree != nullptr) {
        wlr_scene_node_set_enabled(&m_shadow.tree->node, false);
      }
      return;
    }
    const bool sized = m_captured.width > 0 && m_captured.height > 0;
    const bool travels = targeted();
    const bool shrinks = travels || (m_shrinkTo < 1.0 && sized);
    const double closeProgress = 1.0 - std::clamp(m_alpha.current(), 0.0, 1.0);
    const double scale = shrinks && !travels ? std::lerp(1.0, m_shrinkTo, closeProgress) : 1.0;
    int width = std::max(1, static_cast<int>(std::lround(m_captured.width * scale)));
    int height = std::max(1, static_cast<int>(std::lround(m_captured.height * scale)));
    int x = m_canvasX + (shrinks ? (m_captured.width - width) / 2 : 0);
    int y = m_canvasY + (shrinks ? (m_captured.height - height) / 2 : 0) + static_cast<int>(std::lround(m_slide.current()));
    if (travels) {
      const wlr_box end = endBox();
      const auto toward = [progress = m_travel.current()](int from, int to) {
        return static_cast<int>(std::lround(std::lerp(static_cast<double>(from), static_cast<double>(to), progress)));
      };
      x = toward(m_canvasX, end.x);
      y = toward(m_canvasY, end.y);
      width = std::max(1, toward(m_captured.width, end.width));
      height = std::max(1, toward(m_captured.height, end.height));
    }
    m_shown = {x, y, width, height};
    wlr_scene_node_set_position(&m_tree->node, x, y);
    if (m_shadow.tree != nullptr) {
      wlr_scene_node_set_position(&m_shadow.tree->node, x, y);
    }
    (void)wlr_scene_node_set_animation_output_clip(&m_tree->node, nullptr);
    wlr_scene_node_set_enabled(&m_tree->node, true);
    if (m_shadow.tree != nullptr) {
      wlr_scene_node_set_enabled(&m_shadow.tree->node, true);
    }
    if (shrinks) {
      applyShrink(width, height);
      return;
    }
    wlr_scene_tree_set_clip(m_tree, nullptr);
    if (m_shadow.tree != nullptr) {
      wlr_scene_tree_set_clip(m_shadow.tree, nullptr);
    }
  }

  void CloseSnapshots::Snapshot::setTarget(const wlr_box& box, const std::array<double, 4>& speed) {
    m_target = box;
    if (m_hold == Hold::None) {
      m_alpha.snap(1.0);
      m_slide.snap(0.0);
      m_travel.snap(0.0);
      m_travel.settleSpring(
          1.0, motionSpring(Tokens::springClose),
          progressSpeed({m_canvasX, m_canvasY, m_captured.width, m_captured.height}, endBox(), speed)
      );
    }
    applyPresentation();
  }

  void CloseSnapshots::Snapshot::end() {
    m_taken = true;
    m_hold = Hold::None;
    m_alpha.snap(0.0);
    m_slide.snap(0.0);
    m_travel.snap(1.0);
    for (wlr_scene_tree* tree : {m_tree, m_shadow.tree}) {
      if (tree != nullptr) {
        wlr_scene_node_set_enabled(&tree->node, false);
      }
    }
  }

  void CloseSnapshots::Snapshot::drop(wlr_scene_tree* parking) {
    end();
    for (wlr_scene_tree* tree : {m_tree, m_shadow.tree}) {
      if (tree != nullptr) {
        wlr_scene_node_reparent(&tree->node, parking);
      }
    }
  }

  std::optional<WindowMotion> CloseSnapshots::Snapshot::take() {
    if (m_taken || !m_visible || !hasActiveAnimations()) {
      return std::nullopt;
    }
    int parentX = 0;
    int parentY = 0;
    if (m_tree->node.parent != nullptr) {
      wlr_scene_node_coords(&m_tree->node.parent->node, &parentX, &parentY);
    }
    WindowMotion motion{.box = {m_shown.x + parentX, m_shown.y + parentY, m_shown.width, m_shown.height}};
    motion.alpha = std::clamp(m_alpha.current(), 0.0, 1.0);
    motion.alphaSpeed = m_alpha.animating() ? m_alpha.velocity() : 0.0;
    motion.speed = boxSpeed(
        {m_canvasX, m_canvasY, m_captured.width, m_captured.height}, endBox(),
        targeted() ? (m_travel.animating() ? m_travel.velocity() : 0.0) : -motion.alphaSpeed
    );
    // The next tick reaps it: destroying it here could invalidate a running one.
    end();
    return motion;
  }

  void CloseSnapshots::Snapshot::present(int canvasX, int canvasY, bool visible) {
    m_canvasX = canvasX;
    m_canvasY = canvasY;
    m_visible = visible;
    applyPresentation();
  }

  bool CloseSnapshots::Snapshot::tickAnimations(double nowMsec) {
    if (m_taken) {
      return false;
    }
    if (m_hold == Hold::Armed) {
      m_hold = Hold::Timing;
      m_heldSinceMsec = nowMsec;
    }
    if (m_hold == Hold::Timing) {
      if (nowMsec - m_heldSinceMsec >= kMaxHoldMs) {
        m_hold = Hold::None;
      }
      return m_hold != Hold::None;
    }
    const bool travelled = m_travel.tick(nowMsec);
    // The eye follows the window to its icon: it stays opaque until the icon's own face returns (rulebook 7.4).
    if (travelled && m_alpha.target() > 0.0 && m_travel.current() >= Tokens::motionReturnFaceGate) {
      m_alpha.settleSpring(0.0, motionSpring(Tokens::springFadeOut));
    }
    const bool movedAlpha = m_alpha.tick(nowMsec);
    const bool movedSlide = m_slide.tick(nowMsec);
    if (travelled && m_alpha.target() == 0.0 && !m_alpha.animating()) {
      m_travel.snap(1.0);
    }
    if (m_perBufferFade || (m_travel.animating() && !m_alpha.animating())) {
      wlr_scene_node_set_animation(&m_tree->node, static_cast<unsigned>(m_event), nullptr, nullptr);
    } else {
      bindAnimationEffect(&m_tree->node, m_event, m_alpha, -1.0F);
    }

    if (!movedAlpha && !movedSlide && !travelled) {
      return false;
    }
    applyFade();
    applyPresentation();
    return m_alpha.animating() || m_slide.animating() || m_travel.animating();
  }

  void CloseSnapshots::Snapshot::applyFade() {
    // A lifecycle shader fades the whole snapshot at once, so its buffers and borders stay opaque under it.
    const FadeFacts facts{
        .animating = true,
        .customEffect = m_effects.animationEffect(m_event) != nullptr,
        .builtinEffect = m_effects.lifecycleEffect(m_event) != nullptr,
        .alphaEquivalent = m_perBufferFade,
        .slideStyle = m_slide.target() != m_slide.from(),
    };
    const float alpha = fadeAlpha(facts, static_cast<float>(m_alpha.current()));
    for (const Buffer& buffer : m_buffers) {
      wlr_scene_buffer_set_opacity(buffer.node, std::clamp(buffer.baseOpacity * alpha, 0.0F, 1.0F));
    }
    for (const Rect& rect : m_rects) {
      auto color = rect.color;
      for (float& channel : color)
        channel *= alpha;
      wlr_scene_rect_set_color(rect.node, color.data());
    }
    for (const Blur& blur : m_blurs)
      wlr_scene_blur_set_alpha(blur.node, blur.baseAlpha * alpha);
    for (auto& border : m_borders) {
      float innerColor[4];
      float outerColor[4];
      premultiplied(innerColor, border.innerColor, alpha);
      premultiplied(outerColor, border.outerColor, alpha);
      wlr_scene_border_set_colors(border.node, innerColor, outerColor);
    }

    if (m_shadow.node != nullptr) {
      auto color = m_shadow.color;
      // The analytic shadow follows the raw fade even under a lifecycle shader, and the slide curve while sliding.
      color[3] *= effectSlides(facts) ? alpha : std::clamp(static_cast<float>(m_alpha.current()), 0.0F, 1.0F);
      wlr_scene_shadow_set_color(m_shadow.node, color.data());
    }
  }

  CloseSnapshots::CloseSnapshots(AnimationLoop& loop, EffectRegistry& effects, wlr_scene_tree& parking)
      : m_loop(loop), m_effects(effects), m_parking(parking) {}

  CloseSnapshots::~CloseSnapshots() = default;

  CloseSnapshotId CloseSnapshots::animate(
      Output* output, wlr_scene_tree* tree, wlr_scene_tree* content, std::vector<BorderSnapshot> borders,
      const wlr_box& box, std::optional<CloseStyle> overrides, ShadowSnapshot shadow, int topExtension
  ) {
    int durationMs = 0;
    AnimationCurve curve{.easing = Easing::Snappy};
    std::string style = "fade";
    double scale = 0.8;
    if (overrides) {
      durationMs = overrides->held ? 1 : overrides->durationMs;
      curve = overrides->curve;
      style = overrides->style;
      scale = overrides->scale;
    } else {
      const auto& animation = animationSettings();
      const auto& close = animation.windowsOut;
      if (!animation.enabled || !close.enabled) {
        if (shadow.tree != nullptr) {
          wlr_scene_node_destroy(&shadow.tree->node);
        }
        wlr_scene_node_destroy(&tree->node);
        return kInvalidCloseSnapshot;
      }
      durationMs = close.durationMs;
      curve = close.curve;
      style = close.style;
      scale = close.scale;
    }
    // A dark output draws no frame, and only a frame lets a finished snapshot go.
    if (durationMs <= 0 || output->dpmsOff()) {
      if (shadow.tree != nullptr) {
        wlr_scene_node_destroy(&shadow.tree->node);
      }
      wlr_scene_node_destroy(&tree->node);
      return kInvalidCloseSnapshot;
    }

    const CloseSnapshotId id = m_nextId++;
    m_snapshots.push_back(
        std::make_unique<Snapshot>(
            m_loop, m_effects, id, output, tree, content, std::move(borders), box, durationMs, curve, style, scale,
            overrides ? overrides->event : AnimationEvent::WindowsOut, shadow, topExtension,
            overrides && overrides->held
        )
    );
    return id;
  }

  CloseSnapshots::Snapshot* CloseSnapshots::find(CloseSnapshotId id) const {
    const auto found = std::ranges::find(m_snapshots, id, &Snapshot::id);
    return found != m_snapshots.end() ? found->get() : nullptr;
  }

  void CloseSnapshots::present(CloseSnapshotId id, int canvasX, int canvasY, bool visible) {
    if (Snapshot* snapshot = find(id); snapshot != nullptr) {
      snapshot->present(canvasX, canvasY, visible);
    }
  }

  void CloseSnapshots::setTarget(CloseSnapshotId id, const wlr_box& box, const std::array<double, 4>& speed) {
    if (Snapshot* snapshot = find(id); snapshot != nullptr) {
      snapshot->setTarget(box, speed);
    }
  }

  std::optional<WindowMotion> CloseSnapshots::take(CloseSnapshotId id) {
    Snapshot* snapshot = find(id);
    return snapshot != nullptr ? snapshot->take() : std::nullopt;
  }

  void CloseSnapshots::hold(CloseSnapshotId id) {
    if (Snapshot* snapshot = find(id); snapshot != nullptr) {
      snapshot->hold();
    }
  }

  void CloseSnapshots::release(CloseSnapshotId id) {
    if (Snapshot* snapshot = find(id); snapshot != nullptr) {
      snapshot->release();
    }
  }

  void CloseSnapshots::drop(CloseSnapshotId id) {
    Snapshot* snapshot = find(id);
    if (snapshot == nullptr) {
      return;
    }
    if (m_loop.ticking()) {
      snapshot->drop(&m_parking);
      return;
    }
    std::erase_if(m_snapshots, [snapshot](const auto& entry) { return entry.get() == snapshot; });
  }

  bool CloseSnapshots::alive(CloseSnapshotId id) const { return find(id) != nullptr; }

  void CloseSnapshots::reap() {
    // A snapshot only exists while fading out, so a settled one is finished.
    std::erase_if(m_snapshots, [](const auto& snapshot) { return !snapshot->hasActiveAnimations(); });
  }

  void CloseSnapshots::removeFor(const Output& output) {
    std::erase_if(m_snapshots, [&output](const auto& snapshot) { return snapshot->animatesOn(&output); });
  }

  void CloseSnapshots::clear() { m_snapshots.clear(); }

} // namespace andromeda
