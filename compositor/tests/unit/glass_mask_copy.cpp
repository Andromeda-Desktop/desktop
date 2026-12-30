// The frozen copy of a glass clock (GlassMask::copyInto), which fades as the session unlocks, is the glass that was
// shown: the letters, their shape and what stands in front of them. It lives on without the clock it was made of.
#include "check.h"
#include "scene/glass_mask.h"

// clang-format off
#include "wlr.h"
// clang-format on

extern "C" {
#include <andromedafx/types/linked_node.h>
#include <wlr/interfaces/wlr_buffer.h>
}

namespace {

  void testBufferDestroy(wlr_buffer* buffer) { wlr_buffer_finish(buffer); }

  // Nothing renders here.
  constexpr wlr_buffer_impl kTestBufferImpl = {
      .destroy = testBufferDestroy,
      .get_dmabuf = nullptr,
      .get_shm = nullptr,
      .begin_data_ptr_access = nullptr,
      .end_data_ptr_access = nullptr,
  };

  wlr_scene_blur* blurIn(wlr_scene_tree& tree) {
    wlr_scene_node* child;
    wl_list_for_each(child, &tree.children, link) {
      if (child->type == WLR_SCENE_NODE_BLUR) {
        return wlr_scene_blur_from_node(child);
      }
    }
    return nullptr;
  }

  const wlr_buffer* frontOf(wlr_scene_blur* glass) {
    linked_node* node = glass != nullptr ? linked_nodes_get_sibling(&glass->front_source) : nullptr;
    if (node == nullptr) {
      return nullptr;
    }
    const wlr_scene_buffer* front;
    front = wl_container_of(node, front, blur);
    return front->buffer;
  }

  struct Copy {
    wlr_scene* scene = wlr_scene_create();
    wlr_scene_tree* lock = wlr_scene_tree_create(&scene->tree);
    wlr_scene_tree* frame = wlr_scene_tree_create(&scene->tree);
    wlr_buffer mask{};
    wlr_buffer front{};
    andromeda::DskSurfaceManager::State state{};

    Copy() {
      wlr_buffer_init(&mask, &kTestBufferImpl, 200, 80);
      wlr_buffer_init(&front, &kTestBufferImpl, 200, 80);
      state.glassMask = &mask;
      state.glassMaskBox = {40, 20, 200, 80};
      state.glassMaskShape = {.spread = 6.0F, .thickness = 12.0F};
      state.glassMaskSerial = 1;
      state.glassMaskFrontSerial = 1;
    }
    ~Copy() {
      wlr_scene_node_destroy(&scene->tree.node);
      wlr_buffer_drop(&mask);
      wlr_buffer_drop(&front);
    }
    Copy(const Copy&) = delete;
    Copy& operator=(const Copy&) = delete;

    // The copy, after the clock and its nodes are gone.
    wlr_scene_blur* make() {
      {
        andromeda::GlassMask glass;
        glass.update(lock, nullptr, &state);
        glass.copyInto(frame);
        glass.hide();
      }
      wlr_scene_node_destroy(&lock->node);
      return blurIn(*frame);
    }
  };

} // namespace

ANDROMEDA_TEST(theCopyHasTheLettersAndTheirPlace) {
  Copy copy;
  wlr_scene_blur* glass = copy.make();
  CHECK(glass != nullptr);
  if (glass == nullptr) {
    return;
  }
  const wlr_scene_buffer* mask = wlr_scene_blur_get_transparency_mask_source(glass);
  CHECK(mask != nullptr && mask->buffer == &copy.mask);
  CHECK_EQ(glass->node.x, 40);
  CHECK_EQ(glass->node.y, 20);
  CHECK_EQ(glass->shape_spread, 6.0F);
  CHECK_EQ(glass->shape_thickness, 12.0F);
  CHECK(frontOf(glass) == nullptr);
}

ANDROMEDA_TEST(whatStandsInFrontStaysInFrontOfTheCopy) {
  Copy copy;
  copy.state.glassMaskFront = &copy.front;
  wlr_scene_blur* glass = copy.make();
  CHECK(frontOf(glass) == &copy.front);
  CHECK(glass != nullptr && glass->front_strength == 1.0F);
}

int main() { return RUN_TESTS(); }
