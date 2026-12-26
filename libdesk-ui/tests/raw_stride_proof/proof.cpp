#include "render/backend/gles_texture_manager.h"
#include "render/backend/baseline_gles_texture_manager.h"
#include "core/log.h"
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <chrono>
#include <cstdlib>
#include <time.h>
#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
// Only the logger sink is replaced. No private user data is in this synthetic fixture.
std::string withoutPrivatePaths(std::string_view s){return std::string(s);}
namespace detail {void logMessage(LogLevel,const char*,std::string_view s){std::fprintf(stderr,"%.*s\n",static_cast<int>(s.size()),s.data());}}
void req(bool ok,const char* s){if(!ok)throw std::runtime_error(s);}
void resetStore(){glPixelStorei(GL_UNPACK_ALIGNMENT,1);glPixelStorei(0x0cf2,0);glPixelStorei(0x0cf3,0);glPixelStorei(0x0cf4,0);}
std::vector<std::uint8_t> grab(TextureHandle h,int w,int v,int level,GLuint fb){
 glBindFramebuffer(GL_FRAMEBUFFER,fb);
 glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,h.id.value(),level);
 req(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE,"FBO incomplete");
 std::vector<std::uint8_t> x(static_cast<std::size_t>(w)*v*4);
 glReadPixels(0,0,w,v,GL_RGBA,GL_UNSIGNED_BYTE,x.data());req(glGetError()==GL_NO_ERROR,"readback");
 glBindFramebuffer(GL_FRAMEBUFFER,0);return x;
}
double cpu(){timespec t{};clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t);return double(t.tv_sec)*1e3+double(t.tv_nsec)*1e-6;}
double wall(){return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();}
double q(std::vector<double> x,double p){std::sort(x.begin(),x.end());return x[static_cast<std::size_t>((x.size()-1)*p)];}
int main(){
 try{
 using Platform=EGLDisplay(*)(EGLenum,void*,const EGLint*);
 const auto get=reinterpret_cast<Platform>(eglGetProcAddress("eglGetPlatformDisplayEXT"));req(get,"platform");
 EGLDisplay d=get(0x31dd,nullptr,nullptr);req(d&&eglInitialize(d,nullptr,nullptr)==EGL_TRUE&&eglBindAPI(EGL_OPENGL_ES_API)==EGL_TRUE,"egl");
 const EGLint cfgs[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES2_BIT,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
 EGLConfig cfg{};EGLint n=0;req(eglChooseConfig(d,cfgs,&cfg,1,&n)&&n==1,"config");
 const EGLint ca[]={EGL_CONTEXT_CLIENT_VERSION,2,EGL_NONE},pa[]={EGL_WIDTH,16,EGL_HEIGHT,16,EGL_NONE};
 auto c=eglCreateContext(d,cfg,EGL_NO_CONTEXT,ca);auto surface=eglCreatePbufferSurface(d,cfg,pa);req(c&&surface&&eglMakeCurrent(d,surface,surface,c),"bind");
 std::string_view renderer(reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
 std::printf("%.*s\n",static_cast<int>(renderer.size()),renderer.data());
 const bool native=std::getenv("ANDROMEDA_RAW_MANAGER_REQUIRE_HD520")!=nullptr;
 req(native?(renderer.find("Intel")!=renderer.npos&&(renderer.find("520")!=renderer.npos||renderer.find("SKL")!=renderer.npos)):renderer.find("llvmpipe")!=renderer.npos,"wrong GPU selected");
 req(std::string_view(reinterpret_cast<const char*>(glGetString(GL_VERSION))).find("OpenGL ES 3.")!=std::string_view::npos,"ES3");
 {
 BaselineGlesTextureManager baseline; GlesTextureManager candidate;
 GLuint fb=0;glGenFramebuffers(1,&fb);std::mt19937 rng(7341);
 // Without probing, the new capability flag is false and the original padded path must still work.
 if(!std::getenv("ANDROMEDA_RAW_MANAGER_TIMING_ONLY")){
  std::array<std::uint8_t,24> tiny{};for(auto& c:tiny)c=static_cast<std::uint8_t>(rng());
  resetStore();
  auto a=baseline.loadFromRaw(tiny.data(),tiny.size(),2,2,12,PixmapFormat::RGBA);
  auto b=candidate.loadFromRaw(tiny.data(),tiny.size(),2,2,12,PixmapFormat::RGBA);
  req(a.valid()&&b.valid()&&grab(a,2,2,0,fb)==grab(b,2,2,0,fb),"unprobed path mismatch");
  baseline.unload(a);candidate.unload(b);
 }
 baseline.probeExtensions();candidate.probeExtensions();
 unsigned cases=0,levels=0,subOk=0,subRefused=0,preserved=0,baseHooks=0,candHooks=0;
 baseline.setBeforeChange([&](TextureId id){req(id.valid(),"baseline before-change id");++baseHooks;});
 candidate.setBeforeChange([&](TextureId id){req(id.valid(),"candidate before-change id");++candHooks;});
 if(!std::getenv("ANDROMEDA_RAW_MANAGER_TIMING_ONLY")) for(auto fmt:{PixmapFormat::RGBA,PixmapFormat::BGRA,PixmapFormat::ARGB,PixmapFormat::RGB,PixmapFormat::BGR}){
  int channels=fmt==PixmapFormat::RGB||fmt==PixmapFormat::BGR?3:4;
  for(auto size:{std::array{1,1},std::array{7,5},std::array{113,97},std::array{640,479}})
   for(int pad:{0,1,28,65})for(bool mip:{false,true})for(bool trim:{false,true}){
    int w=size[0],h=size[1],stride=w*channels+pad;
    std::size_t bytes=trim?static_cast<std::size_t>(stride)*(h-1)+w*channels:static_cast<std::size_t>(stride)*h;
    std::vector<std::uint8_t> src(bytes,0xa5);
    for(int y=0;y<h;y++)for(int x=0;x<w*channels;x++)src[static_cast<std::size_t>(y)*stride+x]=static_cast<std::uint8_t>(rng());
    resetStore();
    auto a=baseline.loadFromRaw(src.data(),src.size(),w,h,stride,fmt,mip);
    const bool direct=(fmt==PixmapFormat::RGBA || (fmt==PixmapFormat::BGRA && std::string_view(reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS))).find("GL_EXT_texture_format_BGRA8888")!=std::string_view::npos))&&pad>0&&stride%4==0&&src.size()>=static_cast<std::size_t>(h)*stride;
    if(direct){glPixelStorei(GL_UNPACK_ALIGNMENT,8);glPixelStorei(0x0cf2,3);glPixelStorei(0x0cf3,1);glPixelStorei(0x0cf4,2);}
    auto b=candidate.loadFromRaw(src.data(),src.size(),w,h,stride,fmt,mip);
    req(a.valid()&&b.valid(),"raw creation");
    req(a.width==b.width&&a.height==b.height&&a.sourceWidth==b.sourceWidth&&a.sourceHeight==b.sourceHeight&&a.opaque==b.opaque&&a.brightLuminance==b.brightLuminance,"handle contract");
    if(direct){for(auto pair:{std::pair{GL_UNPACK_ALIGNMENT,8},std::pair{0x0cf2,3},std::pair{0x0cf3,1},std::pair{0x0cf4,2}}){GLint val;glGetIntegerv(pair.first,&val);req(val==pair.second,"restore pixelstore");}++preserved;}
    resetStore();
    int W=w,H=h,k=0;
    do {req(grab(a,W,H,k,fb)==grab(b,W,H,k,fb),"raw pixel or mip mismatch");++levels;if(!mip||(W==1&&H==1))break;W=std::max(1,W/2);H=std::max(1,H/2);++k;}while(true);
    std::array<std::uint8_t,4> patch{12,34,56,77};
    bool ar=baseline.updateSubImage(a,patch.data(),0,0,1,1,TextureDataFormat::Rgba),br=candidate.updateSubImage(b,patch.data(),0,0,1,1,TextureDataFormat::Rgba);
    req(ar==br,"mutable texture update changed status");
    req(grab(a,w,h,0,fb)==grab(b,w,h,0,fb),"mutable texture update changed pixels");
    if(ar)++subOk;else ++subRefused;
    baseline.unload(a);candidate.unload(b);req(!a.valid()&&!b.valid(),"unload");
    ++cases;
   }
 }
 if(cases){
   req(baseHooks==candHooks&&baseHooks==cases*2,"texture mutation/unload hook count changed");
   // Global mip policy overrides a requested mip upload on both arms.
   TextureManager::setGlobalMipmapsEnabled(false);
   std::array<std::uint8_t,24> tiny{};resetStore();
   auto a=baseline.loadFromRaw(tiny.data(),tiny.size(),2,2,12,PixmapFormat::RGBA,true);
   auto b=candidate.loadFromRaw(tiny.data(),tiny.size(),2,2,12,PixmapFormat::RGBA,true);
   req(a.valid()&&b.valid(),"mip policy load");
   for(auto h:{a,b}){glBindTexture(GL_TEXTURE_2D,h.id.value());GLint mode=0;glGetTexParameteriv(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,&mode);req(mode==GL_LINEAR,"global mip policy changed");}
   req(grab(a,2,2,0,fb)==grab(b,2,2,0,fb),"global mip policy pixels");
   auto staleA=a,staleB=b;baseline.unload(a);candidate.unload(b);
   TextureManager::setGlobalMipmapsEnabled(true);
   baseline.abandonGpuResources();candidate.abandonGpuResources();
   baseline.probeExtensions();candidate.probeExtensions();
   std::array<std::uint8_t,4> patch{1,2,3,4};
   req(!baseline.updateSubImage(staleA,patch.data(),0,0,1,1,TextureDataFormat::Rgba),"baseline stale generation");
   req(!candidate.updateSubImage(staleB,patch.data(),0,0,1,1,TextureDataFormat::Rgba),"candidate stale generation");
   std::printf("PASS unprobed compatibility, global mip override, hook counts=%u, stale generation rejected\n",baseHooks);
 }
 baseline.setBeforeChange({});candidate.setBeforeChange({});
 glDeleteFramebuffers(1,&fb);
 if(cases)std::printf("PASS actual manager pairs=%u raw mip levels=%u mutable update success=%u matching refusals=%u direct state restored=%u\n",cases,levels,subOk,subRefused,preserved);
 if(std::getenv("ANDROMEDA_RAW_MANAGER_TIMING_ONLY") || std::getenv("ANDROMEDA_RAW_MANAGER_TIMING")){
  for(auto fmt:{PixmapFormat::RGBA,PixmapFormat::BGRA})for(auto size:{std::array{1920,1080},std::array{3840,2160}})for(int pad:{0,64})for(bool mip:{false,true}){
   int w=size[0],h=size[1],stride=w*4+pad;
   std::vector<std::uint8_t> src(static_cast<std::size_t>(h)*stride);
   for(auto& byte:src)byte=static_cast<std::uint8_t>(rng());
   std::array<std::vector<double>,2> submits,finishes;
   std::vector<double> ratios;
   for(int i=0;i<18;i++){
    std::array<double,2> us{};
    for(int j=0;j<2;j++){
     int arm=(i+j)%2;TextureManager& mgr=arm?static_cast<TextureManager&>(candidate):static_cast<TextureManager&>(baseline);
     resetStore();glFinish();const double w0=wall(),c0=cpu();
     auto image=mgr.loadFromRaw(src.data(),src.size(),w,h,stride,fmt,mip);
     double submit=cpu()-c0;glFinish();double finish=wall()-w0;
     req(image.valid(),"timed manager load failed");mgr.unload(image);
     if(i>=4){submits[arm].push_back(submit);finishes[arm].push_back(finish);us[arm]=submit;}
    }
    if(i>=4&&us[0]>0)ratios.push_back(us[1]/us[0]);
   }
   std::printf("fmt=%d size=%dx%d padbytes=%d mip=%d cpu=%.3f/%.3f->%.3f/%.3f ratio=%.3f/%.3f finish=%.3f->%.3f ms\n",static_cast<int>(fmt),w,h,pad,mip,q(submits[0],.5),q(submits[0],.95),q(submits[1],.5),q(submits[1],.95),q(ratios,.5),q(ratios,.95),q(finishes[0],.5),q(finishes[1],.5));std::fflush(stdout);
  }
 }
 }
 eglMakeCurrent(d,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);eglDestroySurface(d,surface);eglDestroyContext(d,c);eglTerminate(d);
 }catch(const std::exception&e){std::fprintf(stderr,"FAIL %s\n",e.what());return 1;}
}
