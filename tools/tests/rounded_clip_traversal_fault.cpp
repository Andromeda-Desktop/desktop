// Opt-in actual renderer fault probe: link against desk_ui with -Wl,--wrap=glGenTextures, not in the production binary.
// Both allocator formats fail only for the grouped deep-mask texture allocations. Tests use offscreen targets.
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include <GLES2/gl2.h>
#include <cassert>
#include <cstdio>
#include <memory>
#include <vector>
#include <algorithm>

static bool fail_mask_textures = false;
static int injected = 0;
extern "C" void __real_glGenTextures(GLsizei n, GLuint* textures);
extern "C" void __wrap_glGenTextures(GLsizei n, GLuint* textures) {
  // The deep mask allocates 2 RGBA8 or 4 dual RGBA4 textures; ordinary target allocation is not faulted.
  if (fail_mask_textures && (n==2 || n==4)) {
    ++injected;
    std::fill_n(textures,n,0U);
  } else {
    __real_glGenTextures(n,textures);
  }
}

constexpr int size=384;
struct Scene { std::unique_ptr<Node> root; RectNode* leaf; };
static Scene makeScene(int clips) {
  Scene scene{std::make_unique<Node>(),nullptr};
  scene.root->setSize(size,size);
  Node* parent=scene.root.get();
  for(int i=0;i<clips;++i) {
    auto n=std::make_unique<Node>();
    n->setSize(64,64);
    n->setClipChildren(true);
    n->setClipRadii(Radii(i==0?32.f:1.f));
    auto* next=n.get();
    parent->addChild(std::move(n)); parent=next;
  }
  auto leaf=std::make_unique<RectNode>();
  leaf->setSize(64,64);
  leaf->setStyle(RoundedRectStyle{.fill=rgba(1,1,1,1),.softness=0.f});
  scene.leaf=leaf.get();
  parent->addChild(std::move(leaf));
  return scene;
}
static void prepare(RenderContext& c,RenderTarget& t) {
  t.createOffscreen(c); t.setContentScale(1); t.setLogicalSize(size,size); t.resize(size,size);
}
static std::vector<uint8_t> read(RenderContext& c,RenderTarget& t) {
  std::vector<uint8_t> data(size*size*4);
  assert(c.readPixels(t,data)); return data;
}
int main() {
  GlSharedContext shared; shared.initializeSurfaceless();
  RenderContext context; context.initialize(shared);
  RenderTarget target, reference;
  prepare(context,target); prepare(context,reference);
  auto shallow=makeScene(3),deep=makeScene(4);
  assert(context.renderScene(target,shallow.root.get()));
  const auto expected=read(context,target);
  assert(context.finishedOffscreenTexture(target).valid());
  shallow.root->clearDirty();
  target.forgetPixels();
  fail_mask_textures=true;
  assert(!context.renderScene(target,deep.root.get()));
  assert(injected==2);
  assert(target.pixelsForgotten());
  std::vector<uint8_t> invalid(size*size*4);
  assert(!context.readPixels(target,invalid));
  assert(!context.finishedOffscreenTexture(target).valid());
  // Even if caller has consumed scene damage, forgotten pixels force the retry.
  deep.root->clearDirty();
  fail_mask_textures=false;
  assert(context.renderScene(target,deep.root.get()));
  assert(!target.pixelsForgotten());
  assert(context.finishedOffscreenTexture(target).valid());
  assert(read(context,target)==expected);
  deep.root->clearDirty();
  std::puts("initial deep-mask allocation fails closed, no snapshot/readback, complete retry matches shallow reference PASS");

  // Changing a small corner rebinds a smaller damage tile. If the backend must allocate it,
  // fail both formats and require next successful frame to restore all pixels.
  deep.leaf->setStyle(RoundedRectStyle{.fill=rgba(0,1,0,1),.softness=0.f});
  deep.root->clearDirty();
  deep.leaf->markPaintDirty({0,0,16,16});
  const int oldInjected=injected;
  fail_mask_textures=true;
  const bool drawn=context.renderScene(target,deep.root.get());
  fail_mask_textures=false;
  if(injected!=oldInjected) {
    assert(!drawn && injected==oldInjected+2);
    assert(target.pixelsForgotten() && !context.readPixels(target,invalid));
    assert(!context.finishedOffscreenTexture(target).valid());
    deep.root->clearDirty();
    assert(context.renderScene(target,deep.root.get()));
    assert(context.renderScene(reference,deep.root.get()));
    assert(read(context,target)==read(context,reference));
    std::puts("partial corner mask allocation failure invalidates target; full retry matches independent full frame PASS");
  } else {
    std::puts("partial corner retained mask; no allocation fault injected (not scored)");
  }
  target.destroy(); reference.destroy(); context.cleanup(); shared.cleanup();
}
