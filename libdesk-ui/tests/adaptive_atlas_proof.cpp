#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

std::uint64_t textAtlasProofGrowths() noexcept;

namespace {
  void check(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}

  std::string cjk(int first,int count){
    std::string out;
    for(int i=0;i<count;++i){
      const unsigned cp=static_cast<unsigned>(0x4e00+first+i);
      out.push_back(static_cast<char>(0xe0|(cp>>12)));
      out.push_back(static_cast<char>(0x80|((cp>>6)&63)));
      out.push_back(static_cast<char>(0x80|(cp&63)));
    }
    return out;
  }

  struct Result {
    std::vector<std::vector<std::uint8_t>> frames;
    std::uint64_t growths=0;
  };

  Result render(int initial,float scale,bool heavy){
    const auto mode=std::to_string(initial);
    check(setenv("ANDROMEDA_TEST_ATLAS_INITIAL",mode.c_str(),1)==0,"proof env");
    const int w=heavy?1280:640,h=heavy?720:360;
    const int bw=static_cast<int>(w*scale),bh=static_cast<int>(h*scale);
    const auto before=textAtlasProofGrowths();
    GlSharedContext shared;
    shared.initializeSurfaceless();
    RenderContext context;
    context.initialize(shared);
    RenderTarget target;
    target.createOffscreen(context);
    target.setContentScale(scale);
    target.setLogicalSize(w,h);
    target.resize(bw,bh);
    check(target.isReady()&&context.makeCurrent(target),"offscreen context");
    Node root;
    root.setSize(w,h);
    auto background=std::make_unique<RectNode>();
    background->setSize(w,h);
    background->setStyle({.fill={0.12F,0.16F,0.22F,1}});
    root.addChild(std::move(background));
    std::vector<Label*> rows;
    const char* labels[]={"Calculator 123 + 456","Menu ▾  ▏  ✓  ⌘  ⏻","नेपाली  العربية  Ελληνικά","Synthetic emoji 🙂 ✨","File 01 – café – résumé"};
    for(int i=0;i<(heavy?20:5);++i){
      auto text=std::make_unique<Label>();
      text->setPosition(20+(i%3)*0.25F,20+i*(heavy?33.0F:54.0F));
      text->setFontSize(heavy?23.0F+(i%3)*2:16.0F+i*2);
      text->setColor(Color{0.95F,0.92F,0.89F,1});
      text->setMaxWidth(static_cast<float>(w-40));
      text->setText(heavy?cjk(i*36,36):std::string(labels[i]));
      rows.push_back(static_cast<Label*>(root.addChild(std::move(text))));
    }
    Result result;
    for(int frame=0;frame<4;++frame){
      if(frame==1){
        rows[0]->setText(heavy?cjk(900,36):"Calculator 124 + 457");
      }else if(frame==2){
        rows.back()->setText(heavy?cjk(1300,36):"File 02 – café – résumé");
        rows[1]->setPosition(21.5F,heavy?53.3F:74.3F);
      }else if(frame==3){
        target.forgetPixels();
      }
      for(auto* row:rows)row->measure(target.renderer());
      root.layout(target.renderer());
      check(context.renderScene(target,&root),"render frame");
      auto& pixels=result.frames.emplace_back(static_cast<std::size_t>(bw)*bh*4);
      check(context.readPixels(target,pixels),"read frame");
      root.clearDirty();
    }
    check(result.frames[0]!=result.frames[1],"scene does not change");
    result.growths=textAtlasProofGrowths()-before;
    std::printf("ATLASPROOF summary initial=%d scale=%.1f heavy=%d growths=%llu complete_frames=%zu\n",
        initial,scale,static_cast<int>(heavy),static_cast<unsigned long long>(result.growths),result.frames.size());
    target.destroy();
    context.cleanup();
    shared.cleanup();
    return result;
  }
}

int main(){
  try{
    bool exact=true;
    unsigned comparisons=0;
    for(float scale:{1.0F,1.5F})for(bool heavy:{false,true}){
      const auto old=render(0,scale,heavy);
      check(old.growths==0,"old fixed atlas unexpectedly grew");
      for(int size:{256,512}){
        const auto small=render(size,scale,heavy);
        for(std::size_t i=0;i<old.frames.size();++i){
          ++comparisons;
          std::size_t changed=0;int maxcode=0;
          for(std::size_t j=0;j<old.frames[i].size();++j){
            const int delta=std::abs(static_cast<int>(old.frames[i][j])-static_cast<int>(small.frames[i][j]));
            changed+=delta!=0;maxcode=std::max(maxcode,delta);
          }
          std::printf("ATLASPROOF pixels initial=%d scale=%.1f heavy=%d frame=%zu changed=%zu maxcode=%d\n",
              size,scale,static_cast<int>(heavy),i,changed,maxcode);
          exact=exact&&changed==0;
        }
        // A small page may still grow in some control, but 512 must cover the small UI to save memory.
        if(!heavy&&size==512&&small.growths!=0){
          std::fprintf(stderr,"512-page small control grew\n");exact=false;
        }
        if(heavy&&size==256&&small.growths==0){
          std::fprintf(stderr,"heavy test did not exercise growth\n");exact=false;
        }
      }
    }
    std::printf("ATLASPROOF complete comparisons=%u exact=%d\n",comparisons,static_cast<int>(exact));
    return exact?0:1;
  }catch(const std::exception& e){
    std::fprintf(stderr,"atlas proof: %s\n",e.what());
    return 1;
  }
}
