#include "chrome/popup_motion.h"

#include "core/animation_loop.h"
#include "output/output.h"
#include "scene/buffer_copy.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace andromeda {

  namespace {
    std::vector<pixman_box32_t> boxesOf(const pixman_region32_t* region) {
      if (region == nullptr) {
        return {};
      }
      int count = 0;
      const pixman_box32_t* boxes = pixman_region32_rectangles(region, &count);
      return {boxes, boxes + count};
    }

    // The boxes where `motion` has them, from (x, y). The caller ends the region.
    void grownRegion(
        pixman_region32_t* out, const std::vector<pixman_box32_t>& boxes, const GrowMotion& motion, int x, int y
    ) {
      pixman_region32_init(out);
      for (const pixman_box32_t& rest : boxes) {
        const wlr_box box = motion.apply({rest.x1, rest.y1, rest.x2 - rest.x1, rest.y2 - rest.y1});
        pixman_region32_union_rect(
            out, out, box.x - x, box.y - y, static_cast<unsigned>(box.width), static_cast<unsigned>(box.height)
        );
      }
    }

    GrowMotion anchored(GrowMotion motion, const PopupPlace& place) {
      motion.setAnchor(
          std::clamp(place.anchorX, 0.0, static_cast<double>(place.width)),
          std::clamp(place.anchorY, 0.0, static_cast<double>(place.height))
      );
      return motion;
    }

    // The popup's origin in the coordinates of its host; nullopt while the popup is hidden.
    std::optional<wlr_box> boxInHost(const PopupPlace& place) {
      int x = 0;
      int y = 0;
      int hostX = 0;
      int hostY = 0;
      if (place.host == nullptr
          || place.surfaces == nullptr
          || !wlr_scene_node_coords(&place.surfaces->node.parent->node, &x, &y)) {
        return std::nullopt;
      }
      wlr_scene_node_coords(&place.host->node, &hostX, &hostY);
      return wlr_box{x - hostX, y - hostY, place.width, place.height};
    }

    void putAtRest(const PopupPlace& place) {
      wlr_scene_subsurface_tree_set_scale(&place.surfaces->node, place.scale);
      wlr_scene_node_set_position(&place.surfaces->node, place.surfaceX, place.surfaceY);
      wlr_scene_node_set_surface_opacity(&place.surfaces->node, 1.0F);
    }
  } // namespace

  void drawPopupGlass(
      SurfaceBlur& blur, const PopupGlass& glass, const GrowMotion& motion, wlr_scene_tree* tree, wlr_surface* surface,
      const wlr_box& geometry, wlr_scene_buffer* mask
  ) {
    const wlr_box box = motion.apply({0, 0, geometry.width, geometry.height});
    pixman_region32_t region;
    grownRegion(&region, glass.region.value_or(std::vector<pixman_box32_t>{}), motion, box.x, box.y);
    blur.setAlpha(motion.opacity());
    blur.setExactShape(std::nullopt, 0.0F);
    blur.setMaterial(glass.material);
    blur.update(
        tree, surface, box, geometry, corner_radii_none(), nullptr, glass.options, 1.0F, mask,
        glass.region ? &region : nullptr
    );
    pixman_region32_fini(&region);
  }

  void PopupMotion::open(PopupReturns& returns, const PopupPlace& place, bool fadeOnly) {
    if (place.surfaces == nullptr) {
      return;
    }
    if (const std::optional<wlr_box> box = boxInHost(place)) {
      m_grow = returns.take(place.host, *box).value_or(GrowMotion{});
    } else {
      m_grow = GrowMotion{};
    }
    m_grow.setFadeOnly(fadeOnly);
    m_grow.open();
    apply(place);
  }

  void PopupMotion::apply(const PopupPlace& place) {
    if (place.surfaces == nullptr) {
      return;
    }
    if (!m_grow.animating()) {
      putAtRest(place);
      return;
    }
    m_grow = anchored(std::move(m_grow), place);
    const wlr_box box = m_grow.apply({0, 0, place.width, place.height});
    const double k = m_grow.scale();
    wlr_scene_subsurface_tree_set_scale(&place.surfaces->node, place.scale / k);
    wlr_scene_node_set_position(
        &place.surfaces->node, box.x + static_cast<int>(std::lround(place.surfaceX * k)),
        box.y + static_cast<int>(std::lround(place.surfaceY * k))
    );
    wlr_scene_node_set_surface_opacity(&place.surfaces->node, m_grow.opacity());
  }

  void PopupMotion::close(
      PopupReturns& returns, AnimationLoop& loop, DskSurfaceManager* dsk, Output* output, const PopupPlace& place,
      const PopupGlass* glass
  ) {
    if (place.surfaces == nullptr) {
      return;
    }
    m_grow.close();
    if (m_grow.animating() && output != nullptr) {
      returns.show(std::make_unique<PopupReturn>(loop, dsk, output, place, anchored(m_grow, place), glass));
    }
    m_grow.open(false);
    putAtRest(place);
  }

  PopupReturn::PopupReturn(
      AnimationLoop& loop, DskSurfaceManager* dsk, Output* output, const PopupPlace& place, const GrowMotion& motion,
      const PopupGlass* glass
  )
      : m_loop(loop), m_output(output), m_host(place.host), m_motion(motion), m_width(place.width),
        m_height(place.height) {
    m_loop.add(*this);
    const std::optional<wlr_box> box = boxInHost(place);
    if (!box) {
      return;
    }
    m_tree = wlr_scene_tree_create(place.host);
    wlr_scene_node_set_position(&m_tree->node, box->x, box->y);
    wlr_scene_node_set_capture_excluded(&m_tree->node, wlr_scene_node_capture_excluded(&place.surfaces->node));

    // The unmap already hid the surfaces.
    const bool enabled = place.surfaces->node.enabled;
    putAtRest(place);
    wlr_scene_node_set_enabled(&place.surfaces->node, true);
    for (wlr_scene_buffer* buffer : copyShownBuffers(place.surfaces, m_tree, dsk)) {
      m_pictures.push_back({
          .node = SceneNodeRef<wlr_scene_buffer>(buffer),
          .box = {buffer->node.x + place.surfaceX, buffer->node.y + place.surfaceY, buffer->dst_width, buffer->dst_height},
          .opacity = buffer->opacity,
          .clip = boxesOf(wlr_scene_node_get_clip_region(&buffer->node)),
      });
    }
    wlr_scene_node_set_enabled(&place.surfaces->node, enabled);
    if (m_pictures.empty()) {
      static_cast<void>(take());
      return;
    }
    if (glass != nullptr) {
      m_glass = *glass;
      m_glass->options.always = true; // the surface that says whether blur shows is gone
      if (glass->options.ignoreAlpha > 0.0F) {
        const auto root = std::ranges::find_if(m_pictures, [&place](const Picture& picture) {
          return picture.box.x == place.surfaceX && picture.box.y == place.surfaceY;
        });
        m_mask = root != m_pictures.end() ? root->node.get() : m_pictures.front().node.get();
      }
    }
    apply();
    m_output->requestFrame();
  }

  PopupReturn::~PopupReturn() {
    m_loop.remove(*this);
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
    }
  }

  bool PopupReturn::coveredBy(const wlr_scene_tree* host, const wlr_box& box) const {
    const wlr_box own{m_tree != nullptr ? m_tree->node.x : 0, m_tree != nullptr ? m_tree->node.y : 0, m_width, m_height};
    wlr_box common{};
    return m_tree != nullptr && host == m_host && wlr_box_intersection(&common, &own, &box);
  }

  GrowMotion PopupReturn::take() {
    if (wlr_scene_tree* tree = m_tree.release()) {
      wlr_scene_node_destroy(&tree->node);
    }
    return m_motion;
  }

  bool PopupReturn::tickAnimations(double nowMsec) {
    if (m_motion.tick(nowMsec)) {
      apply();
    }
    return hasActiveAnimations();
  }

  void PopupReturn::apply() {
    if (m_tree == nullptr) {
      return;
    }
    for (Picture& picture : m_pictures) {
      const wlr_box box = m_motion.apply(picture.box);
      wlr_scene_node_set_position(&picture.node->node, box.x, box.y);
      wlr_scene_buffer_set_dest_size(picture.node, box.width, box.height);
      wlr_scene_buffer_set_opacity(picture.node, picture.opacity * m_motion.opacity());
      if (!picture.clip.empty()) {
        std::vector<pixman_box32_t> clip = picture.clip;
        for (pixman_box32_t& rect : clip) {
          rect.x1 += picture.box.x;
          rect.x2 += picture.box.x;
          rect.y1 += picture.box.y;
          rect.y2 += picture.box.y;
        }
        pixman_region32_t region;
        grownRegion(&region, clip, m_motion, box.x, box.y);
        wlr_scene_node_set_clip_region(&picture.node->node, &region);
        pixman_region32_fini(&region);
      }
    }
    if (m_glass) {
      drawPopupGlass(m_blur, *m_glass, m_motion, m_tree, nullptr, {0, 0, m_width, m_height}, m_mask);
    }
  }

  void PopupReturns::show(std::unique_ptr<PopupReturn> picture) {
    if (picture->hasActiveAnimations()) {
      m_pictures.push_back(std::move(picture));
    }
  }

  std::optional<GrowMotion> PopupReturns::take(const wlr_scene_tree* host, const wlr_box& box) {
    std::optional<GrowMotion> motion;
    for (const auto& picture : m_pictures) {
      if (picture->coveredBy(host, box)) {
        motion = picture->take();
      }
    }
    return motion;
  }

  void PopupReturns::reap() {
    std::erase_if(m_pictures, [](const auto& picture) { return !picture->hasActiveAnimations(); });
  }

  void PopupReturns::removeOutput(const Output* output) {
    std::erase_if(m_pictures, [output](const auto& picture) { return picture->animatesOn(output); });
  }

} // namespace andromeda
