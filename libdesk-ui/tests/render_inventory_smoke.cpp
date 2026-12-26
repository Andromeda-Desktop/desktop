#include "render/backend/render_backend.h"
#include "render/core/texture_manager.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "render/scene/text_node.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
  void check(bool value, const char* what) {
    if (!value) throw std::runtime_error(what);
  }
}

int main() {
  try {
    constexpr int w=640,h=360;
    GlSharedContext shared;
    shared.initializeSurfaceless();
    RenderContext context;
    context.initialize(shared);
    RenderTarget target;
    target.createOffscreen(context);
    target.setContentScale(1.0F);
    target.setLogicalSize(w,h);
    target.resize(w,h);
    check(target.isReady()&&context.makeCurrent(target),"offscreen target");
    Node root;
    root.setSize(w,h);
    auto background=std::make_unique<RectNode>();
    background->setSize(w,h);
    background->setStyle({.fill={0.12F,0.16F,0.22F,1}});
    root.addChild(std::move(background));
    const char* labels[]={"Calculator 123 + 456","Menu ▾  ▏  ✓  ⌘  ⏻","Symbols ↩ ← → • …","Synthetic emoji 🙂","Text at second size"};
    for(int i=0;i<5;++i){
      auto text=std::make_unique<TextNode>();
      text->setPosition(20,20+i*54);
      text->setFontSize(16+i*2);
      text->setColor({0.95F,0.92F,0.89F,1});
      text->setText(labels[i]);
      root.addChild(std::move(text));
    }
    root.layout(target.renderer());
    check(context.renderScene(target,&root),"render scene");
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(w)*h*4);
    check(context.readPixels(target,pixels),"read pixels");
    bool varied=false;
    for(std::size_t i=4;i<pixels.size();i+=4)if(pixels[i]!=pixels[0]||pixels[i+1]!=pixels[1]||pixels[i+2]!=pixels[2]){varied=true;break;}
    check(varied,"content is not uniform");
    std::array<std::uint8_t,7*5*4> rgba{};
    rgba.fill(127);
    auto& textures=context.textureManager();
    auto texture=textures.loadFromRgba(rgba.data(),7,5,true);
    check(texture.valid(),"owned texture");
    auto extra=context.backend().createFramebuffer(64,32);
    check(static_cast<bool>(extra),"extra framebuffer");
    std::fputs("INVENTORY_SNAPSHOT\n",stderr);
    std::fflush(stderr);
    extra.reset();
    textures.unload(texture);
    target.destroy();
    context.cleanup();
    shared.cleanup();
    std::puts("renderer inventory smoke passed");
    return 0;
  }catch(const std::exception& e){
    std::fprintf(stderr,"renderer inventory smoke: %s\n",e.what());
    return 1;
  }
}
