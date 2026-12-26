#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "ui/controls/label.h"

#include <GLES2/gl2.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cerrno>
#include <cstring>
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <time.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

std::uint64_t textAtlasProofGrowths() noexcept;
std::uint64_t textAtlasProofFallbacks() noexcept;
std::uint64_t textAtlasMultiProofDraws() noexcept;

namespace {
  void check(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}
  double cpuMs(){timespec ts{};clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts);return static_cast<double>(ts.tv_sec)*1000+static_cast<double>(ts.tv_nsec)*1e-6;}
  double wallMs(){return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();}
struct OwnPmu {
  int leader=-1, member=-1;
  static int open(std::uint64_t config,int group) {
    perf_event_attr a{};
    a.type=PERF_TYPE_HARDWARE; a.size=sizeof(a); a.config=config;
    a.disabled=group<0; a.exclude_kernel=1; a.exclude_hv=1;
    a.read_format=PERF_FORMAT_GROUP|PERF_FORMAT_TOTAL_TIME_ENABLED|PERF_FORMAT_TOTAL_TIME_RUNNING;
    // Own current thread only, no host or other-process inspection; permission failure stays a missing counter.
    return static_cast<int>(syscall(SYS_perf_event_open,&a,0,-1,group,PERF_FLAG_FD_CLOEXEC));
  }
  OwnPmu(){
    leader=open(PERF_COUNT_HW_INSTRUCTIONS,-1);
    if(leader>=0)member=open(PERF_COUNT_HW_CPU_CYCLES,leader);
    if(leader<0||member<0){std::fprintf(stderr,"own PMU unavailable: %s\n",std::strerror(errno));closeAll();}
  }
  void closeAll(){if(member>=0)close(member);if(leader>=0)close(leader);member=leader=-1;}
  ~OwnPmu(){closeAll();}
  void start(){if(leader>=0&&(ioctl(leader,PERF_EVENT_IOC_RESET,PERF_IOC_FLAG_GROUP)!=0||ioctl(leader,PERF_EVENT_IOC_ENABLE,PERF_IOC_FLAG_GROUP)!=0))closeAll();}
  std::array<double,2> stop(){
    if(leader<0)return {-1,-1};
    if(ioctl(leader,PERF_EVENT_IOC_DISABLE,PERF_IOC_FLAG_GROUP)!=0){closeAll();return {-1,-1};}
    std::array<std::uint64_t,5> v{};
    if(read(leader,v.data(),sizeof(v))!=static_cast<ssize_t>(sizeof(v))||v[0]!=2||v[1]==0||v[1]!=v[2]||v[3]==0||v[4]==0){closeAll();return {-1,-1};}
    return {static_cast<double>(v[3]),static_cast<double>(v[4])};
  }
};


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

  std::string cjkPermuted(int row,int count) {
    std::string out;
    for(int i=0;i<count;++i) out+=cjk(((row*count+i)*137)%720,1);
    return out;
  }

  std::vector<std::uint8_t> renderCap(float scale,bool reference) {
    setenv("ANDROMEDA_TEST_ATLAS_INITIAL","512",1);
    setenv("ANDROMEDA_TEST_ATLAS_CAP","1",1);
    if(reference)setenv("ANDROMEDA_TEST_ATLAS_FORCE_RASTER","1",1);
    else unsetenv("ANDROMEDA_TEST_ATLAS_FORCE_RASTER");
    const auto before=textAtlasProofFallbacks();
    const auto growthBefore=textAtlasProofGrowths();
    const int w=1280,h=720,bw=static_cast<int>(w*scale),bh=static_cast<int>(h*scale);
    GlSharedContext shared;
    shared.initializeSurfaceless();
    RenderContext context;context.initialize(shared);
    RenderTarget target;target.createOffscreen(context);target.setContentScale(scale);target.setLogicalSize(w,h);target.resize(bw,bh);
    check(target.isReady()&&context.makeCurrent(target),"cap offscreen");
    Node root;root.setSize(w,h);
    auto background=std::make_unique<RectNode>();
    background->setSize(w,h);background->setStyle({.fill={0.12F,0.16F,0.22F,1}});
    root.addChild(std::move(background));
    auto label=std::make_unique<Label>();
    label->setPosition(20,20);label->setFontSize(23);label->setMaxWidth(1240);label->setMaxLines(20);
    label->setColor(Color{0.95F,0.92F,0.89F,1});
    std::string text;
    for(int i=0;i<20;++i){if(i)text+='\n';text+=cjk(i*36,36);}
    label->setText(text);auto* row=static_cast<Label*>(root.addChild(std::move(label)));
    row->measure(target.renderer());root.layout(target.renderer());
    check(context.renderScene(target,&root),"cap frame");
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(bw)*bh*4);
    check(context.readPixels(target,pixels),"cap read");
    check(std::count_if(pixels.begin(),pixels.end(),[](std::uint8_t v){return v>200;})>static_cast<std::ptrdiff_t>(bw)*bh,"cap text must draw");
    root.clearDirty();target.forgetPixels();
    check(context.renderScene(target,&root),"cap cache frame");
    std::vector<std::uint8_t> again(pixels.size());check(context.readPixels(target,again),"cap cache read");check(pixels==again,"cap cache changed output");
    context.invalidateGlyphTexturesNextFrame();target.forgetPixels();
    check(context.renderScene(target,&root),"cap reset frame");check(context.readPixels(target,again),"cap reset read");check(pixels==again,"cap reset changed output");
    const auto admitted=textAtlasProofGrowths()-growthBefore,falls=textAtlasProofFallbacks()-before;
    check(admitted==0,"cap admitted extra page");
    check(reference?falls==0:falls>0,"cap fallback not exercised");
    std::printf("ATLASPROOF cap scale=%.1f reference=%d fallback=%llu extra_pages=%llu\n",scale,static_cast<int>(reference),static_cast<unsigned long long>(falls),static_cast<unsigned long long>(admitted));
    target.destroy();context.cleanup();shared.cleanup();
    unsetenv("ANDROMEDA_TEST_ATLAS_CAP");unsetenv("ANDROMEDA_TEST_ATLAS_FORCE_RASTER");
    return pixels;
  }

  struct Result {
    std::vector<std::vector<std::uint8_t>> frames;
    std::uint64_t growths=0;
    std::uint64_t multi=0;
  };

  Result render(int initial,float scale,bool heavy){
    const auto mode=std::to_string(initial);
    check(setenv("ANDROMEDA_TEST_ATLAS_INITIAL",mode.c_str(),1)==0,"proof env");
    const bool interaction=std::getenv("ANDROMEDA_TEST_ATLAS_INTERACTION")!=nullptr;
    const int w=heavy?1280:640,h=heavy?720:360;
    const int bw=static_cast<int>(w*scale),bh=static_cast<int>(h*scale);
    const auto before=textAtlasProofGrowths();
    const auto multiBefore=textAtlasMultiProofDraws();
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
      const bool mixed=std::getenv("ANDROMEDA_TEST_ATLAS_MIXED")!=nullptr;
      if (mixed&&heavy) text->setSpans(std::make_shared<TextSpans>(TextSpans{
          {.first=0,.last=3,.ink=0xE090C0A0U}, {.first=3,.last=6,.ink=0x70D0F0FFU}}));
      text->setText(heavy?(interaction?"Warm label "+std::to_string(i):cjk(i*36,36)+(mixed?" العربية 🙂 ✨ café":"")):std::string(labels[i]));
      rows.push_back(static_cast<Label*>(root.addChild(std::move(text))));
    }
    Result result;
    if(interaction){
      for(int warm=0;warm<5;++warm){
        rows[0]->setText("Warm label "+std::to_string(warm));
        for(auto* row:rows)row->measure(target.renderer());
        root.layout(target.renderer());
        check(context.renderScene(target,&root),"warm frame");root.clearDirty();glFinish();
      }
    }
    auto pmu=interaction?std::make_unique<OwnPmu>():nullptr;
    for(int frame=0;frame<4;++frame){
      if(interaction)glFinish();
      const auto growth0=textAtlasProofGrowths();
      const auto multi0=textAtlasMultiProofDraws();
      if(pmu)pmu->start();
      const auto w0=wallMs(),c0=cpuMs();
      if(interaction&&frame==0)rows[0]->setText("Warm label ready");
      if(frame==1){
        if(interaction&&heavy){for(int i=0;i<static_cast<int>(rows.size());++i)rows[static_cast<std::size_t>(i)]->setText(cjk(i*36,36)+(std::getenv("ANDROMEDA_TEST_ATLAS_MIXED")?" العربية 🙂 ✨ café":""));}
        else rows[0]->setText(heavy?cjk(900,36):"Calculator 124 + 457");
      }else if(frame==2){
        if(heavy&&std::getenv("ANDROMEDA_TEST_ATLAS_SHUFFLE")){
          for(int i=0;i<static_cast<int>(rows.size());++i) rows[static_cast<std::size_t>(i)]->setText(cjkPermuted(i,36));
        }else{
          rows.back()->setText(heavy?cjk(1300,36):"File 02 – café – résumé");
        }
        rows[1]->setPosition(21.5F,heavy?53.3F:74.3F);
      }else if(frame==3){
        target.forgetPixels();
      }
      for(auto* row:rows)row->measure(target.renderer());
      root.layout(target.renderer());
      const auto layout=cpuMs()-c0;
      check(context.renderScene(target,&root),"render frame");
      const auto submit=cpuMs()-c0;
      if(interaction){
        glFinish();const auto finish=wallMs()-w0;const auto work=pmu->stop();
        std::printf("ATLASMULTI initial=%d scale=%.1f frame=%d multi=%llu\n",initial,scale,frame,static_cast<unsigned long long>(textAtlasMultiProofDraws()-multi0));
        std::printf("ATLASPERF initial=%d scale=%.1f frame=%d growth=%llu layout_ms=%.4f cpu_ms=%.4f finish_ms=%.4f instructions=%.0f cycles=%.0f\n",initial,scale,frame,static_cast<unsigned long long>(textAtlasProofGrowths()-growth0),layout,submit,finish,work[0],work[1]);
      }
      auto& pixels=result.frames.emplace_back(static_cast<std::size_t>(bw)*bh*4);
      check(context.readPixels(target,pixels),"read frame");
      root.clearDirty();
    }
    check(result.frames[0]!=result.frames[1],"scene does not change");
    if(!interaction&&std::getenv("ANDROMEDA_TEST_ATLAS_RESET")){
      context.invalidateGlyphTexturesNextFrame();
      target.forgetPixels();
      check(context.renderScene(target,&root),"glyph reset frame");
      std::vector<std::uint8_t> recovered(static_cast<std::size_t>(bw)*bh*4);
      check(context.readPixels(target,recovered),"glyph reset read");
      check(recovered==result.frames.back(),"glyph reset changed final frame");
      std::printf("ATLASPROOF reset exact initial=%d scale=%.1f heavy=%d\n",initial,scale,static_cast<int>(heavy));
    }
    result.growths=textAtlasProofGrowths()-before;
    result.multi=textAtlasMultiProofDraws()-multiBefore;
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
    if(std::getenv("ANDROMEDA_TEST_ATLAS_CAP_TEST")){
      for(float scale:{1.0F,1.5F}){const auto reference=renderCap(scale,true);const auto candidate=renderCap(scale,false);check(reference==candidate,"cap fallback differs from forced whole-layout raster");}
      std::printf("ATLASPROOF cap fallback exact 2 scales\n");return 0;
    }
    if(std::getenv("ANDROMEDA_TEST_ATLAS_INTERACTION")!=nullptr){
      for(float scale:{1.0F,1.5F}){
        // Rotate baseline/candidate order across two ABBA rounds within one process.
        std::vector<std::vector<std::uint8_t>> reference;
        for(int initial:{0,512,512,0,512,0,0,512}){
          auto sample=render(initial,scale,true);
          if(reference.empty())reference=sample.frames;
          else {check(reference.size()==sample.frames.size(),"frame count");for(std::size_t i=0;i<reference.size();++i){++comparisons;exact=exact&&reference[i]==sample.frames[i];}}
          if(initial==512) {
            check(sample.growths>0,"interaction did not grow candidate");
            if(std::getenv("ANDROMEDA_MULTI_TEXTURE_BATCH")&&std::getenv("ANDROMEDA_TEST_ATLAS_SHUFFLE"))
              check(sample.multi>0,"multitexture shader did not draw");
          }
          else check(sample.growths==0,"fixed page grew");
        }
      }
      std::printf("ATLASPERF complete comparisons=%u exact=%d\n",comparisons,static_cast<int>(exact));
      return exact?0:1;
    }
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
