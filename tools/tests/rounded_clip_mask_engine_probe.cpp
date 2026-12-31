#include "render/core/shader_program.h"
#include "render/core/startup_metrics.h"
#include "protocols/async_file_writer.h"
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

namespace startup_metrics { void recordProgramBuild(double){} void recordProgramPreloaded(){} }
namespace andromeda { void writeFileAsync(std::filesystem::path,std::string,WriteFn,WriteDone){} }

constexpr int W=128, H=96;
constexpr char vertex[]="attribute vec2 p;void main(){gl_Position=vec4(p,0.0,1.0);}";
constexpr char fragment[]="precision highp float;uniform vec4 u_color;void main(){gl_FragColor=u_color;}";
using RGBA=std::vector<unsigned char>;
using Box=std::array<int,4>;
using Color=std::array<float,4>;
using Tri=std::array<float,6>;
const std::array<Tri,3> triangles{{{-1,-1,3,-1,-1,3},{-1,-1,1,-1,-1,1},{-.8f,-.8f,.8f,-.7f,.1f,.9f}}};
const std::array<Box,3> scissors{{{0,0,W,H},{13,9,37,45},{27,31,69,53}}};
const std::array<Color,3> colors{{{.6f,.45f,.45f,.75f},{.1f,.2f,.3f,.5f},{.1f,.4f,.2f,.6f}}};
bool es3=false;
// Fault injection is confined to this harness; production code uses actual GL calls without test hooks.
enum class Fault { None, TextureAllocation, FramebufferStatus, Compile };
Fault fault=Fault::None;
int faultRemaining=0;
bool forceNibbles=false;
GLenum lastMaskType=0;
std::vector<GLuint> allocatedTextures,allocatedFbos;
extern "C" {
void __real_glTexImage2D(GLenum,GLint,GLint,GLsizei,GLsizei,GLint,GLenum,GLenum,const void*);
void __wrap_glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type,const void* data){
 if(fault==Fault::TextureAllocation){if(--faultRemaining==0)fault=Fault::None;width=-1;}
 lastMaskType=type;
 __real_glTexImage2D(target,level,internal,width,height,border,format,type,data);
}
GLenum __real_glCheckFramebufferStatus(GLenum);
GLenum __wrap_glCheckFramebufferStatus(GLenum target){
 GLenum real=__real_glCheckFramebufferStatus(target);
 if(fault==Fault::FramebufferStatus){if(--faultRemaining==0)fault=Fault::None;return GL_FRAMEBUFFER_UNSUPPORTED;}
 if(forceNibbles && lastMaskType==GL_UNSIGNED_BYTE)return GL_FRAMEBUFFER_UNSUPPORTED;
 return real;
}
void __real_glCompileShader(GLuint);
void __wrap_glCompileShader(GLuint shader){
 if(fault==Fault::Compile){fault=Fault::None;const char* bad="not valid GLSL";glShaderSource(shader,1,&bad,nullptr);}
 __real_glCompileShader(shader);
}
void __real_glGenTextures(GLsizei,GLuint*);
void __wrap_glGenTextures(GLsizei n,GLuint* ids){
 __real_glGenTextures(n,ids);
 if(fault==Fault::TextureAllocation||fault==Fault::FramebufferStatus)allocatedTextures.insert(allocatedTextures.end(),ids,ids+n);
}
void __real_glGenFramebuffers(GLsizei,GLuint*);
void __wrap_glGenFramebuffers(GLsizei n,GLuint* ids){
 __real_glGenFramebuffers(n,ids);
 if(fault==Fault::TextureAllocation||fault==Fault::FramebufferStatus)allocatedFbos.insert(allocatedFbos.end(),ids,ids+n);
}
}
GLuint drawVbo=0, drawVao=0;

void checkGL(const char* where){
 auto err=glGetError();
 if(err){std::fprintf(stderr,"%s: GL error 0x%x\n",where,err);std::abort();}
}
void replace(std::string& s,std::string_view a,std::string_view b){
 auto p=s.find(a);
 assert(p!=std::string::npos);
 s.replace(p,a.size(),b);
}
std::string referenceFragment(bool wide){
 std::ifstream f("current.frag");
 std::string s((std::istreambuf_iterator<char>(f)),{});
 replace(s,"precision mediump float;\nvoid main(){gl_FragColor=vec4(1.0);}",
              "precision highp float;\nuniform vec4 u_color;\nvoid main(){gl_FragColor=u_color;}");
 if(wide){
  for(auto name: {"u_clip_axes","u_clip_boxes","u_clip_radii"}){
    replace(s,std::string(name)+"[3]",std::string(name)+"[40]");
  }
  std::string extra;
  for(int i=3;i<40;++i) extra += "if(u_clip_count > "+std::to_string(i)+") coverage *= clip_coverage(u_clip_axes["+std::to_string(i)+"],u_clip_boxes["+std::to_string(i)+"],u_clip_radii["+std::to_string(i)+"]);\n";
  replace(s,"    unclipped_main();",extra+"    unclipped_main();");
 }
 return s;
}
void setReference(const ShaderProgram& p,std::span<const ShaderClip> c){
 p.use();
 glUniform1i(glGetUniformLocation(p.id(),"u_clip_count"),static_cast<GLint>(c.size()));
 std::array<std::array<GLfloat,4>,40> axes,boxes,radii;
 for(size_t i=0;i<c.size();++i){axes[i]=c[i].axes;boxes[i]=c[i].box;radii[i]=c[i].radii;}
 if(!c.empty()){
  glUniform4fv(glGetUniformLocation(p.id(),"u_clip_axes"),c.size(),axes[0].data());
  glUniform4fv(glGetUniformLocation(p.id(),"u_clip_boxes"),c.size(),boxes[0].data());
  glUniform4fv(glGetUniformLocation(p.id(),"u_clip_radii"),c.size(),radii[0].data());
 }
}
ShaderClip clip(float x,float y,float w,float h,std::array<float,4> r,float angle=0,float sx=1,float sy=1){
 float co=std::cos(angle),si=std::sin(angle),cx=x+w*sx/2,cy=y+h*sy/2;
 return {{co/sx,-si/sy,-si/sx,-co/sy},{-(co*cx+si*cy)/sx+w/2+H*si/sx,(si*cx-co*cy)/sy+h/2+H*co/sy,w,h},r};
}
ShaderClip sameClip(float r){return clip(0,0,64,64,{r,r,r,r});}

void primitive(const ShaderProgram& p,size_t i){
 auto& c=colors[i];
 glUniform4fv(glGetUniformLocation(p.id(),"u_color"),1,c.data());
 auto& tri=triangles[i];auto a=static_cast<GLuint>(glGetAttribLocation(p.id(),"p"));
 if(es3)glBindVertexArray(drawVao);
 glBindBuffer(GL_ARRAY_BUFFER,drawVbo);
 glBufferData(GL_ARRAY_BUFFER,sizeof(Tri),tri.data(),GL_STREAM_DRAW);
 glVertexAttribPointer(a,2,GL_FLOAT,GL_FALSE,0,nullptr);
 glEnableVertexAttribArray(a);
 glDrawArrays(GL_TRIANGLES,0,3);
 glDisableVertexAttribArray(a);
}
void clear(){
 glBindFramebuffer(GL_FRAMEBUFFER,0);
 glViewport(0,0,W,H);
 glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
 glDisable(GL_SCISSOR_TEST);glDisable(GL_DITHER);glDisable(GL_BLEND);
 glDisable(GL_DEPTH_TEST);glDisable(GL_STENCIL_TEST);glDisable(GL_CULL_FACE);
 glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);glDisable(GL_SAMPLE_COVERAGE);
 if(es3)glDisable(GL_RASTERIZER_DISCARD);
 glClearColor(.1f,.2f,.3f,.5f);glClear(GL_COLOR_BUFFER_BIT);
 glEnable(GL_BLEND);glBlendFuncSeparate(GL_ONE,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
}
RGBA read(){
 RGBA out(W*H*4);
 glReadPixels(0,0,W,H,GL_RGBA,GL_UNSIGNED_BYTE,out.data());
 checkGL("read");
 return out;
}
RGBA reference(ShaderProgram& p,std::span<const ShaderClip> clips){
 clear();setReference(p,clips);
 for(size_t i=0;i<scissors.size();++i){
  auto sc=scissors[i]; glEnable(GL_SCISSOR_TEST);glScissor(sc[0],sc[1],sc[2],sc[3]);
  primitive(p,i);
 }
 return read();
}
RGBA candidate(ShaderProgram& p,ShaderClipMask& mask,std::span<const ShaderClip> clips,
               bool failure=false){
 clear();
 for(size_t i=0;i<scissors.size();++i){
  auto sc=scissors[i];glEnable(GL_SCISSOR_TEST);glScissor(sc[0],sc[1],sc[2],sc[3]);
  if(failure) ShaderProgram::failClips();
  else if(clips.size()<=ShaderProgram::kMaxClips) ShaderProgram::setClips(clips);
  else {
   const int x=sc[0]&~1,y=sc[1]&~1;
   ShaderClipTile tile{x,y,sc[0]+sc[2]-x,sc[1]+sc[3]-y};
   if(!mask.build(clips,tile,es3)){std::cerr<<"mask build: "<<mask.error()<<"\n";std::abort();}
   ShaderProgram::setClipMask(mask.texture(),mask.lowTexture(),mask.tile(),es3);
  }
  // The real wrapper must leave the active texture unit alone after binding the mask.
  glActiveTexture(GL_TEXTURE3);p.use();GLint active=0;glGetIntegerv(GL_ACTIVE_TEXTURE,&active);assert(active==GL_TEXTURE3);
  primitive(p,i);
 } 
 return read();
}
std::vector<long long> snapshot(){
 std::vector<long long> o;
 auto get=[&](GLenum e,int n=1){std::array<GLint,4> v{};glGetIntegerv(e,v.data());for(int i=0;i<n;++i)o.push_back(v[i]);};
 get(GL_CURRENT_PROGRAM);get(GL_FRAMEBUFFER_BINDING);get(GL_VIEWPORT,4);get(GL_SCISSOR_BOX,4);
 get(GL_ACTIVE_TEXTURE);get(GL_TEXTURE_BINDING_2D);get(GL_ARRAY_BUFFER_BINDING);
 get(GL_BLEND_SRC_RGB);get(GL_BLEND_DST_RGB);get(GL_BLEND_SRC_ALPHA);get(GL_BLEND_DST_ALPHA);
 std::array<GLboolean,4> cm{};glGetBooleanv(GL_COLOR_WRITEMASK,cm.data());for(auto b:cm)o.push_back(b);
 for(auto t:{GL_BLEND,GL_DITHER,GL_SCISSOR_TEST,GL_DEPTH_TEST,GL_STENCIL_TEST,GL_CULL_FACE,GL_SAMPLE_ALPHA_TO_COVERAGE,GL_SAMPLE_COVERAGE})o.push_back(glIsEnabled(t));
 if(es3){get(GL_READ_FRAMEBUFFER_BINDING);get(GL_VERTEX_ARRAY_BINDING);get(GL_PIXEL_UNPACK_BUFFER_BINDING);o.push_back(glIsEnabled(GL_RASTERIZER_DISCARD));}
 GLint prev=0;glGetIntegerv(GL_ACTIVE_TEXTURE,&prev);
 for(GLenum u:{GL_TEXTURE6,GL_TEXTURE7}){glActiveTexture(u);get(GL_TEXTURE_BINDING_2D);if(es3)get(GL_SAMPLER_BINDING);}glActiveTexture(prev);
 GLint attrs=0;glGetIntegerv(GL_MAX_VERTEX_ATTRIBS,&attrs);
 for(int i=0;i<attrs;++i){
  for(auto e:{GL_VERTEX_ATTRIB_ARRAY_ENABLED,GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,GL_VERTEX_ATTRIB_ARRAY_SIZE,GL_VERTEX_ATTRIB_ARRAY_TYPE,GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,GL_VERTEX_ATTRIB_ARRAY_STRIDE}){
   GLint v=0;glGetVertexAttribiv(i,e,&v);o.push_back(v);
  }
  void* ptr=nullptr;glGetVertexAttribPointerv(i,GL_VERTEX_ATTRIB_ARRAY_POINTER,&ptr);o.push_back(reinterpret_cast<std::uintptr_t>(ptr));
 }
 checkGL("snapshot");
 return o;
}
void verifyState(ShaderProgram& p,ShaderClipMask& mask,const std::vector<ShaderClip>& clips){
 std::array<GLuint,2> sentinelTextures{},samplers{};
 GLuint readFbo=0, drawFbo=0, unpack=0;
 glGenTextures(2,sentinelTextures.data());
 if(es3)glGenSamplers(2,samplers.data());
 for(int i=0;i<2;++i){glActiveTexture(GL_TEXTURE6+i);glBindTexture(GL_TEXTURE_2D,sentinelTextures[i]);
  if(es3){glSamplerParameteri(samplers[i],GL_TEXTURE_MAG_FILTER,GL_LINEAR);glBindSampler(6+i,samplers[i]);}
 }
 glActiveTexture(GL_TEXTURE3);
 glGenFramebuffers(1,&drawFbo);glBindFramebuffer(GL_FRAMEBUFFER,drawFbo); // intentionally incomplete pre-existing binding
 if(es3){
  glGenFramebuffers(1,&readFbo);glBindFramebuffer(GL_READ_FRAMEBUFFER,readFbo);
  glGenBuffers(1,&unpack);glBindBuffer(GL_PIXEL_UNPACK_BUFFER,unpack);glBufferData(GL_PIXEL_UNPACK_BUFFER,16,nullptr,GL_STATIC_DRAW);
  glBindVertexArray(drawVao);glEnable(GL_RASTERIZER_DISCARD);
 }
 glViewport(3,5,61,57);glScissor(9,11,23,29);glColorMask(GL_FALSE,GL_TRUE,GL_FALSE,GL_TRUE);
 glBlendFuncSeparate(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ZERO);
 for(auto t:{GL_BLEND,GL_DITHER,GL_SCISSOR_TEST,GL_DEPTH_TEST,GL_STENCIL_TEST,GL_CULL_FACE,GL_SAMPLE_ALPHA_TO_COVERAGE,GL_SAMPLE_COVERAGE})glEnable(t);
 glSampleCoverage(.37f,GL_TRUE);
 glUseProgram(p.id());glBindBuffer(GL_ARRAY_BUFFER,drawVbo);
 glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,12,reinterpret_cast<const void*>(8));
 glEnableVertexAttribArray(0);
 checkGL("sentinel setup");
 const auto want=snapshot();
 // Invalid tile and pre-existing GL error must not leak state.
 assert(!mask.build(clips,{1,0,64,64},es3)&&mask.texture()==0);
 assert(snapshot()==want);
 GLint maxSize=0;glGetIntegerv(GL_MAX_TEXTURE_SIZE,&maxSize);
 assert(!mask.build(clips,{0,0,maxSize+1,64},es3)&&mask.texture()==0);
 assert(snapshot()==want);
 glEnable(0xDEAD); // intentional invalid enum: actual GL error, not a manufactured OOM
 assert(!mask.build(clips,{2,4,64,64},es3)&&mask.texture()==0);
 assert(snapshot()==want);
 // GL_SAMPLES on incomplete FBO may return zero, or GL_INVALID_FRAMEBUFFER_OPERATION. Use complete target for success.
 glBindFramebuffer(GL_FRAMEBUFFER,0);
 if(es3)glBindFramebuffer(GL_READ_FRAMEBUFFER,readFbo);
 const auto validWant=snapshot();
 // Actual GL allocation error, injected framebuffer-completeness refusal, real shader compile failure.
 for(auto f:{Fault::TextureAllocation,Fault::FramebufferStatus,Fault::Compile}){
  ShaderClipMask faulty;allocatedTextures.clear();allocatedFbos.clear();fault=f;faultRemaining=f==Fault::Compile?1:2;
  assert(!faulty.build(clips,{2,4,63,65},es3)&&fault==Fault::None&&faulty.texture()==0);
  assert(snapshot()==validWant);
  for(auto t:allocatedTextures)assert(!glIsTexture(t));
  for(auto fb:allocatedFbos)assert(!glIsFramebuffer(fb));
  std::cout<<"fault refused and state restored: "<<faulty.error()<<"\n";
  assert(faulty.build(clips,{2,4,63,65},es3));
  assert(snapshot()==validWant);
  const auto t=faulty.texture();faulty.destroy();assert(!glIsTexture(t));
  assert(snapshot()==validWant);
 }
 if(!mask.build(clips,{2,4,64,64},es3)){std::cerr<<"sentinel build failure: "<<mask.error()<<"\n";std::abort();}
 assert(snapshot()==validWant);
 const auto result=mask.texture(),low=mask.lowTexture();assert(result&&glIsTexture(result));
 mask.releaseImages();assert(!glIsTexture(result)&&(!low||!glIsTexture(low)));
 // Binding 7 was sentinel, not the released image; all captured state remains.
 assert(snapshot()==validWant);
 if(es3){glBindVertexArray(0);glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);glDeleteBuffers(1,&unpack);glBindSampler(6,0);glBindSampler(7,0);glDeleteSamplers(2,samplers.data());glDeleteFramebuffers(1,&readFbo);}
 glBindFramebuffer(GL_FRAMEBUFFER,0);glDeleteFramebuffers(1,&drawFbo);glDeleteTextures(2,sentinelTextures.data());
 std::cout<<"state restore: viewport, read/draw FBO, active selector and reserved texture/sampler, program, VAO/attributes, PBO/VBO, scissor, blend, dither, color mask, failure exits pass\n";
}
int main(int argc,char**argv){
 EGLDisplay display=eglGetDisplay(EGL_DEFAULT_DISPLAY);
 EGLint major=0,minor=0;assert(eglInitialize(display,&major,&minor));assert(eglBindAPI(EGL_OPENGL_ES_API));
 EGLint attrs[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES2_BIT,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_SAMPLE_BUFFERS,0,EGL_NONE},n=0;
 EGLConfig cfg;assert(eglChooseConfig(display,attrs,&cfg,1,&n)&&n);
 EGLint ca[]={EGL_CONTEXT_CLIENT_VERSION,2,EGL_NONE};auto ctx=eglCreateContext(display,cfg,EGL_NO_CONTEXT,ca);assert(ctx!=EGL_NO_CONTEXT);
 EGLint pa[]={EGL_WIDTH,W,EGL_HEIGHT,H,EGL_NONE};auto surf=eglCreatePbufferSurface(display,cfg,pa);assert(surf!=EGL_NO_SURFACE);
 assert(eglMakeCurrent(display,surf,surf,ctx));
 std::string version(reinterpret_cast<const char*>(glGetString(GL_VERSION)));es3=version.starts_with("OpenGL ES 3");
 std::cout<<version<<" / "<<glGetString(GL_RENDERER)<<"\n";
 glGenBuffers(1,&drawVbo);if(es3){glGenVertexArrays(1,&drawVao);glBindVertexArray(drawVao);}
 ShaderProgram old,oracle,actual;
 old.create(vertex,referenceFragment(false).c_str(),ShaderProgram::Clips::Ignore);
 oracle.create(vertex,referenceFragment(true).c_str(),ShaderProgram::Clips::Ignore);
 actual.create(vertex,fragment);
 ShaderClipMask mask;
 std::vector<ShaderClip> same{sameClip(32),sameClip(1),sameClip(1),sameClip(1)};
 if(argc>1 && std::string_view(argv[1])=="--bench"){
   for(int n=0;n<=3;++n){
     const auto clips=std::span<const ShaderClip>(same).first(n);
     std::array<std::vector<double>,2> times;
     for(int round=0;round<10;++round){
       for(int arm=0;arm<2;++arm){
         const bool newer=((round+arm)%2)!=0;
         auto& p=newer?actual:old;
         clear();
         if(newer){ShaderProgram::setClips(clips);p.use();}else setReference(p,clips);
         glFinish();
         auto t=std::chrono::steady_clock::now();
         for(int i=0;i<600;++i){
           p.use();
           primitive(p,i%3);
         }
         glFinish();
         const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();
         if(round!=0)times[newer?1:0].push_back(ms);
       }
     }
     for(auto& v:times)std::sort(v.begin(),v.end());
     std::cout<<n<<" clips: 600 draws old/new median "<<times[0][4]<<" / "<<times[1][4]<<" ms; range "<<times[0].front()<<"–"<<times[0].back()<<" / "<<times[1].front()<<"–"<<times[1].back()<<"\n";
   }
   old.destroy();oracle.destroy();actual.destroy();glDeleteBuffers(1,&drawVbo);if(es3)glDeleteVertexArrays(1,&drawVao);
   eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);eglDestroyContext(display,ctx);eglDestroySurface(display,surf);eglTerminate(display);return 0;
 }
 forceNibbles=argc>1 && std::string_view(argv[1])=="--nibbles";
 if(forceNibbles)std::cout<<"forcing actual RGBA4 fallback across all comparisons\n";
 verifyState(actual,mask,same);
 std::vector<std::vector<ShaderClip>> cases;
 for(int i=0;i<=3;++i)cases.emplace_back(same.begin(),same.begin()+i);
 cases.push_back(same);
 cases.emplace_back(33,sameClip(1));cases.back()[0]=sameClip(32);
 std::mt19937 gen(20261231);
 auto rand=[&](float lo,float hi){return std::uniform_real_distribution<float>(lo,hi)(gen);};
 const std::array<int,8> counts{4,5,7,8,12,20,33,40};
 for(int k=0;k<150;++k){
  auto& cs=cases.emplace_back();const auto count=counts[k%counts.size()];
  for(int j=0;j<count;++j){
   float w=rand(42,146),h=rand(36,114);
   std::array<float,4> rr{rand(.2f,std::min(w,h)/2),rand(.2f,std::min(w,h)/2),rand(.2f,std::min(w,h)/2),rand(.2f,std::min(w,h)/2)};
   cs.push_back(clip(rand(-8,15),rand(-8,15),w,h,rr,rand(-.35f,.35f),rand(.75f,1.25f),rand(.75f,1.25f)));
  }
 }
 int failed=0;size_t byteDiffs=0;int maxDiff=0;
 for(size_t i=0;i<cases.size();++i){
  auto& clips=cases[i];
  auto ref=reference(clips.size()<=3?old:oracle,clips);
  auto got=candidate(actual,mask,clips);
  if(ref!=got){
   ++failed;size_t n=0;
   for(size_t j=0;j<ref.size();++j)if(ref[j]!=got[j]){++n;maxDiff=std::max(maxDiff,std::abs(int(ref[j])-int(got[j])));}
   byteDiffs+=n;
   if(failed<=3)std::cout<<"DIFF case "<<i<<" clips "<<clips.size()<<" bytes "<<n<<"\n";
  }
 }
 if(forceNibbles){assert(mask.lowTexture()!=0);}
 std::cout<<cases.size()<<" actual ShaderProgram/ShaderClipMask oracle comparisons, "<<failed<<" different cases, "<<byteDiffs<<" bytes, max "<<maxDiff<<"\n";
 auto failedPixels=candidate(actual,mask,same,true);
 clear();auto empty=read();assert(failedPixels==empty);
 std::cout<<"failed mask sentinel produces zero coverage; no leaked primitive\n";
 ShaderProgram::setClips({});
 // Keep actual old-context resources alive, abandon their names on an independently created context.
 glActiveTexture(GL_TEXTURE0);
 assert(mask.build(same,{2,4,63,65},es3));
 const auto oldName=mask.texture();assert(oldName&&glIsTexture(oldName));
 auto newCtx=eglCreateContext(display,cfg,EGL_NO_CONTEXT,ca);assert(newCtx!=EGL_NO_CONTEXT);
 assert(eglMakeCurrent(display,surf,surf,newCtx));
 GLuint survivor=0;glGenTextures(1,&survivor);glBindTexture(GL_TEXTURE_2D,survivor);
 mask.abandon();actual.abandon();oracle.abandon();old.abandon();
 assert(glIsTexture(survivor));checkGL("new context abandon");
 // Rebuild exact coverage on the new context; its independently owned texture remains valid.
 assert(mask.build(same,{2,4,63,65},es3));assert(glIsTexture(survivor)&&glIsTexture(mask.texture()));
 mask.destroy();glDeleteTextures(1,&survivor);checkGL("new context destroy");
 std::cout<<"context replacement: old GL names abandoned without touching new-context texture; mask rebuild passes\n";
 eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
 eglDestroyContext(display,ctx);eglDestroyContext(display,newCtx);eglDestroySurface(display,surf);eglTerminate(display);
 return failed?1:0;
}
