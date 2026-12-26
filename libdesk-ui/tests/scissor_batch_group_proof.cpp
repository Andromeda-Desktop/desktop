#include "render/backend/render_backend.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/core/texture_manager.h"
#include <GLES2/gl2.h>
#include <EGL/egl.h>
#include <chrono>
#include <time.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <random>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
constexpr float sw=320.0F, sh=240.0F;
void require(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}
double threadMs(){timespec t{};clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t);return static_cast<double>(t.tv_sec)*1e3+static_cast<double>(t.tv_nsec)*1e-6;}
double wallMs(){return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();}
double q(std::vector<double> v,double p){require(!v.empty(),"empty samples");std::sort(v.begin(),v.end());return v[static_cast<std::size_t>((v.size()-1)*p)];}
struct TimerQuery{
 using Gen=void(*)(GLsizei,GLuint*);using Del=void(*)(GLsizei,const GLuint*);using Begin=void(*)(GLenum,GLuint);using End=void(*)(GLenum);using Result=void(*)(GLuint,GLenum,std::uint64_t*);
 Gen gen=reinterpret_cast<Gen>(eglGetProcAddress("glGenQueriesEXT"));Del del=reinterpret_cast<Del>(eglGetProcAddress("glDeleteQueriesEXT"));
 Begin begin=reinterpret_cast<Begin>(eglGetProcAddress("glBeginQueryEXT"));End end=reinterpret_cast<End>(eglGetProcAddress("glEndQueryEXT"));Result result=reinterpret_cast<Result>(eglGetProcAddress("glGetQueryObjectui64vEXT"));
 GLuint id=0;
 explicit TimerQuery(bool enabled){if(enabled){require(gen&&del&&begin&&end&&result,"GPU timer entry unavailable");gen(1,&id);require(id&&glGetError()==GL_NO_ERROR,"GPU timer creation");}}
 ~TimerQuery(){if(id)del(1,&id);}
 void start(){if(id){begin(0x88bf,id);require(glGetError()==GL_NO_ERROR,"GPU timer begin");}}
 double stop(){if(id){end(0x88bf);require(glGetError()==GL_NO_ERROR,"GPU timer end");}glFinish();if(!id)return -1;std::uint64_t ns=0;result(id,0x8866,&ns);GLint disjoint=0;glGetIntegerv(0x8fbb,&disjoint);require(glGetError()==GL_NO_ERROR&&ns>0&&!disjoint,"GPU timer invalid");return static_cast<double>(ns)*1e-6;}
};
struct Sample { std::vector<std::uint8_t> pixels; RenderBackend::BatchStats stats; double cpu=0,finish=0,gpu=0; };
RenderScissor clip(float scale,float x,float y,float w,float h) {
  const auto bw=static_cast<int>(std::lround(sw*scale)),bh=static_cast<int>(std::lround(sh*scale));
  auto x0=std::clamp(static_cast<int>(std::floor(x*scale)),0,bw);
  auto x1=std::clamp(static_cast<int>(std::ceil((x+w)*scale)),0,bw);
  auto y0=std::clamp(static_cast<int>(std::floor((sh-y-h)*scale)),0,bh);
  auto y1=std::clamp(static_cast<int>(std::ceil((sh-y)*scale)),0,bh);
  return {x0,y0,x1-x0,y1-y0};
}
RoundedRectStyle style(int i,bool large=false){
  RoundedRectStyle r;
  const float k=static_cast<float>(i%31)/31.0F;
  r.fill={0.2F+0.5F*k,0.75F-0.5F*k,0.1F+0.7F*k,0.25F+0.5F*k};
  r.radius=Radii{3.0F+k*4.0F,6.0F,4.0F,7.0F};
  r.border={0.6F,0.1F,k,0.4F};r.borderWidth=0.5F+k;r.softness=1.0F;
  if(large&&i%3==0){r.fill.a=1.0F;r.radius=Radii{1.0F};}
  return r;
}
void rect(RenderBackend& b,int i,float x,float y,float w,float h,bool transformed=false,bool large=false){
  auto m=Mat3::translation(x,y);
  if(transformed){m=m*(i%2==0?Mat3::rotation(0.035F):Mat3::scale(-1.0F,1.0F));}
  b.drawRect(sw,sh,w,h,style(i,large),m);
}
void image(RenderBackend& b,TextureId texture,float x,float y,bool direct){
  RenderImageDraw d;d.texture=texture;d.surfaceWidth=sw;d.surfaceHeight=sh;
  d.width=40;d.height=38;d.textureWidth=16;d.textureHeight=16;
  d.transform=Mat3::translation(x,y);d.radius=direct?5.0F:0.0F;d.opacity=0.73F;
  b.drawImage(d);
}
Sample draw(RenderContext& context,RenderTarget& target,TextureId texture,float scale,int scene,int seed,int mode,bool readback,TimerQuery& query){
  unsetenv("ANDROMEDA_TEST_UNCROPPED_RECT_BATCH");unsetenv("ANDROMEDA_TEST_SCISSOR_BATCH_RECTS");
  if(mode)require(setenv(mode==2?"ANDROMEDA_TEST_SCISSOR_BATCH_RECTS":"ANDROMEDA_TEST_UNCROPPED_RECT_BATCH","1",1)==0,"mode");
  auto& b=context.backend();glFinish();query.start();const auto w0=wallMs(),cpuStart=threadMs();
  require(b.beginFrame(target),"begin offscreen frame");
  b.disableScissor();b.setRoundedClips(sw,sh,{});b.setBlendMode(RenderBlendMode::PremultipliedAlpha);
  (void)b.takeBatchStats();b.clear(rgba(0.07F,0.13F,0.21F,1.0F));
  const auto c0=clip(scale,41.3F,16.4F,165.5F,201.2F);
  const auto c1=clip(scale,117.1F,24.3F,149.2F,177.6F);
  if(scene==0){
    b.setScissor(c0);
    for(int i=0;i<128;i++)rect(b,i+seed,23.9F+static_cast<float>(i%4),18.0F+static_cast<float>((i*17)%185),53.4F,26.2F);
  }else if(scene==1){
    for(int i=0;i<96;i++){
      b.setScissor((i/4)%2==0?c0:c1);
      const float x=((i/4)%2==0?26.0F:98.0F);
      rect(b,i+seed,x+static_cast<float>(i%3)*0.3F,25.0F+static_cast<float>((i*13)%165),67.5F,32.3F,i%11==0);
      if(i%8==0){
        RenderRoundedClip rounded{180.0F,200.0F,Radii{10,4,8,6},Mat3::translation(47.2F,20.4F)};
        b.setRoundedClips(sw,sh,std::span<const RenderRoundedClip>(&rounded,1));
      }else if(i%8==4){b.setRoundedClips(sw,sh,{});}
    }
  }else if(scene==2){
    // Direct image can flush only the prefix of a pending hardware-scissor group. Some draws remain owed.
    b.setScissor(c0);rect(b,seed,23.5F,30.4F,81.0F,27.0F);
    image(b,texture,49,35,false);
    rect(b,seed+1,25.3F,130.4F,87.0F,23.0F);
    image(b,texture,51,133,false);
    b.setScissor(c1);
    image(b,texture,102,31,true);
    rect(b,seed+2,99.5F,50.4F,81.0F,30.0F);
    b.disableScissor();image(b,texture,195,71,true);
    b.setScissor(c0);rect(b,seed+3,21.7F,179.1F,89.0F,28.0F,true);
  }else{
    // More than 48 alternating overlapping batches, tex state, blend/rounded-clip switches, layer and resize boundaries.
    std::mt19937 rng(static_cast<unsigned>(seed));
    b.setScissor(c0);
    for(int i=0;i<150;i++){
      float x=24.0F+static_cast<float>(rng()%13),y=35.0F+static_cast<float>(rng()%73);
      rect(b,i+seed,x,y,102.7F,64.2F,i%19==0,true);
      image(b,texture,49.0F+static_cast<float>(rng()%9),71.0F,i%9==0);
      if(i%25==0){
        b.setScissor(c1);rect(b,i+seed,98.8F,30.1F,78.4F,43.3F,true);
        b.setScissor(c0);
      }
      if(i==70){b.flushBatches();b.disableScissor();image(b,texture,230,145,true);b.setScissor(c0);}
      if(i==95){
        auto layer=b.beginLayer(80,64);require(layer.has_value(),"layer allocation");
        b.setScissor({10,7,60,45});
        b.drawRect(80,64,60,40,style(seed),Mat3::translation(0,1.4F));
        b.drawRect(80,64,68,45,style(seed+1),Mat3::translation(7.1F,6.3F));
        b.endLayer();
        RenderImageDraw layerDraw;layerDraw.texture=layer->texture;layerDraw.surfaceWidth=sw;layerDraw.surfaceHeight=sh;
        layerDraw.width=80;layerDraw.height=64;layerDraw.textureWidth=static_cast<float>(layer->textureWidth);layerDraw.textureHeight=static_cast<float>(layer->textureHeight);
        layerDraw.uvRect={0,64.0F/layerDraw.textureHeight,80.0F/layerDraw.textureWidth,-64.0F/layerDraw.textureHeight};
        layerDraw.transform=Mat3::translation(44.1F,111.7F);layerDraw.premultiplied=true;layerDraw.radius=3.0F;
        b.drawImage(layerDraw);
      }
    }
  }
  b.disableScissor();b.setRoundedClips(sw,sh,{});
  require(b.endFrame(target),"end offscreen frame");
  const auto cpu=threadMs()-cpuStart;auto stats=b.takeBatchStats();const auto gpu=query.stop(),finish=wallMs()-w0;
  std::vector<std::uint8_t> out;
  if(readback){out.resize(static_cast<std::size_t>(target.bufferWidth())*target.bufferHeight()*4);require(context.readPixels(target,out),"read full frame");}
  return {std::move(out),stats,cpu,finish,gpu};
}
}
int main(){
 try{
  const bool timing=std::getenv("ANDROMEDA_SCISSOR_TIMING")!=nullptr;
  GlSharedContext shared;shared.initializeSurfaceless();RenderContext context;context.initialize(shared);
  for(float scale:{1.0F,1.25F,1.5F}){
   RenderTarget target;target.createOffscreen(context);target.setContentScale(scale);
   target.setLogicalSize(static_cast<std::uint32_t>(sw),static_cast<std::uint32_t>(sh));
   target.resize(static_cast<std::uint32_t>(std::lround(sw*scale)),static_cast<std::uint32_t>(std::lround(sh*scale)));
   require(target.isReady()&&context.makeCurrent(target),"bind target");
   const auto* name=reinterpret_cast<const char*>(glGetString(GL_RENDERER));require(name,"renderer");
   const std::string_view renderer(name);require(renderer.find("Intel")!=renderer.npos&&(renderer.find("520")!=renderer.npos||renderer.find("SKL")!=renderer.npos),"native HD520 required");
   std::vector<std::uint8_t> rgba(16*16*4);std::mt19937 rng(1872);for(auto&v:rgba)v=static_cast<std::uint8_t>(rng());
   auto texture=context.textureManager().loadFromRgba(rgba.data(),16,16);require(texture.valid(),"texture");
   TimerQuery query(timing);
   for(int scene=0;scene<4;scene++){
    if(timing){
     std::array<std::vector<double>,2> cpu,finish,gpu;std::vector<double> ratio;std::array<std::uint64_t,2> draws{};
     for(int i=0;i<28;i++){
      std::array<double,2> c{};
      for(int j=0;j<2;j++){
       int arm=(i+j)%2;auto v=draw(context,target,texture.id,scale,scene,i,arm?2:0,false,query);
       c[static_cast<std::size_t>(arm)]=v.cpu;
       if(i>=6){auto k=static_cast<std::size_t>(arm);cpu[k].push_back(v.cpu);finish[k].push_back(v.finish);gpu[k].push_back(v.gpu);draws[k]+=v.stats.draws;}
      }
      if(i>=6&&c[0]>0)ratio.push_back(c[1]/c[0]);
     }
     std::printf("scale=%.2f scene=%d paired=%zu old_draws=%llu grouped_draws=%llu cpu=%.4f/%.4f->%.4f/%.4f paired_ratio=%.3f/%.3f finish=%.4f/%.4f->%.4f/%.4f gpu=%.4f/%.4f->%.4f/%.4f\n",scale,scene,ratio.size(),static_cast<unsigned long long>(draws[0]),static_cast<unsigned long long>(draws[1]),q(cpu[0],.5),q(cpu[0],.95),q(cpu[1],.5),q(cpu[1],.95),q(ratio,.5),q(ratio,.95),q(finish[0],.5),q(finish[0],.95),q(finish[1],.5),q(finish[1],.95),q(gpu[0],.5),q(gpu[0],.95),q(gpu[1],.5),q(gpu[1],.95));std::fflush(stdout);continue;
    }
    std::uint64_t baseDraws=0,groupDraws=0,baseItems=0,groupItems=0,oldDraws=0,oldDiff=0;unsigned oldMax=0,oldChanged=0;
    for(int i=0;i<12;i++){
     Sample a,b;
     if(i%2==0){a=draw(context,target,texture.id,scale,scene,i,1,true,query);b=draw(context,target,texture.id,scale,scene,i,2,true,query);}
     else{b=draw(context,target,texture.id,scale,scene,i,2,true,query);a=draw(context,target,texture.id,scale,scene,i,1,true,query);}
     auto old=draw(context,target,texture.id,scale,scene,i,0,true,query);
     oldDraws+=old.stats.draws;if(old.pixels!=b.pixels){++oldChanged;for(std::size_t j=0;j<old.pixels.size();j++)if(old.pixels[j]!=b.pixels[j]){++oldDiff;oldMax=std::max(oldMax,static_cast<unsigned>(std::abs(static_cast<int>(old.pixels[j])-static_cast<int>(b.pixels[j]))));}}
     if(a.pixels!=b.pixels){
      std::size_t different=0;unsigned max=0;for(std::size_t j=0;j<a.pixels.size();j++)if(a.pixels[j]!=b.pixels[j]){++different;max=std::max(max,static_cast<unsigned>(std::abs(static_cast<int>(a.pixels[j])-static_cast<int>(b.pixels[j]))));}
      std::fprintf(stderr,"FAIL scale=%.2f scene=%d seed=%d differing=%zu max=%u\n",scale,scene,i,different,max);return 1;
     }
     baseDraws+=a.stats.draws;groupDraws+=b.stats.draws;baseItems+=a.stats.items;groupItems+=b.stats.items;
    }
    require(baseItems==groupItems,"changed queued draw membership");
    if(scene==0)require(groupDraws<baseDraws,"same-scissor did not reduce draws");
    std::printf("scale=%.2f scene=%d exact=12 items=%llu isolated_draws=%llu grouped_draws=%llu old_draws=%llu old_changed=%u old_channels=%llu old_max=%u\n",scale,scene,static_cast<unsigned long long>(baseItems),static_cast<unsigned long long>(baseDraws),static_cast<unsigned long long>(groupDraws),static_cast<unsigned long long>(oldDraws),oldChanged,static_cast<unsigned long long>(oldDiff),oldMax);
   }
   require(context.makeCurrent(target),"bind before unload");context.textureManager().unload(texture);
  }
  std::puts(timing?"PASS same-process paired timing (witness required)":"PASS 144 complete canonical framebuffer comparisons; actual backend batch counts, not timing");return 0;
 }catch(const std::exception&e){std::fprintf(stderr,"FAIL %s\n",e.what());return 1;}
}
