#include "render/core/shader_program.h"
#include "render/gl_shared_context.h"

#include <GLES3/gl3.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <exception>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

std::vector<GLuint> shaderProofPendingPrograms();

namespace {
constexpr char kVertex[]="attribute vec2 pos; void main() { gl_Position=vec4(pos,0.0,1.0); }";
constexpr char kRed[]="precision mediump float; void main() { gl_FragColor=vec4(1.0,0.0,0.0,1.0); }";
constexpr char kBlue[]="precision mediump float; void main() { gl_FragColor=vec4(0.0,0.0,1.0,1.0); }";
void check(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
std::vector<std::string> binaries(const std::filesystem::path& dir){
  std::vector<std::string> files;
  std::error_code ec;
  if(!std::filesystem::is_directory(dir,ec))return files;
  for(const auto& entry:std::filesystem::directory_iterator(dir)){
    if(entry.path().extension()==".bin"&&entry.is_regular_file()&&entry.file_size()>sizeof(GLenum))files.push_back(entry.path().filename());
  }
  std::sort(files.begin(),files.end());return files;
}
void list(const std::filesystem::path& dir,const std::string& app,const std::vector<std::string>& files){
  std::ofstream out(dir/("preload-"+app),std::ios::trunc);
  for(const auto& file:files)out<<file<<'\n';
  out.close();check(out.good(),"write private preload fixture");
}
}

int main(){
  try{
    const char* cache=std::getenv("XDG_CACHE_HOME");
    check(std::getenv("ANDROMEDA_SHADER_PRELOAD_PROOF")&&cache&&*cache,"private proof cache required");
    const auto dir=std::filesystem::path(cache)/"andromeda"/"gl-programs";
    check(binaries(dir).empty(),"proof cache must be fresh");
    GlSharedContext shared;shared.initializeSurfaceless();check(shared.makeCurrentSurfaceless(),"root current");
    GLint formats=0;glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS,&formats);check(formats>0,"binary program support required");
    {
      ShaderProgram red,blue;
      red.create(kVertex,kRed,ShaderProgram::Clips::Ignore);
      blue.create(kVertex,kBlue,ShaderProgram::Clips::Ignore);
      check(glIsProgram(red.id())&&glIsProgram(blue.id()),"created programs");
      red.destroy();blue.destroy();
    }
    std::vector<std::string> files;
    for(int i=0;i<200;++i){
      files=binaries(dir);
      if(files.size()==2)break;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(files.size()==2,"two private program binaries");
    list(dir,"dot-unused-proof",files);
    int starts=0;shared.preloadPrograms("dot-unused-proof",[&]{++starts;});
    check(starts==1&&shared.makeCurrentSurfaceless(),"preload callback and root");
    const auto pending=shaderProofPendingPrograms();
    check(pending.size()==2,"both cached programs loaded");
    const EGLContext other=shared.createContext(EGL_NO_CONTEXT,"unrelated proof");
    check(eglMakeCurrent(shared.display(),EGL_NO_SURFACE,EGL_NO_SURFACE,other),"unrelated current");
    {
      ShaderProgram independent;
      independent.create(kVertex,kRed,ShaderProgram::Clips::Ignore);
      GLint linked=0;
      glGetProgramiv(independent.id(),GL_LINK_STATUS,&linked);
      check(linked&&shaderProofPendingPrograms().empty(),"unrelated context must not adopt from owner");
      ShaderProgram::saveUsedForPreload();
      independent.destroy();
    }
    check(eglMakeCurrent(shared.display(),EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT),"unrelated unbind");
    ShaderProgram::unregisterPreloadContext(shared.display(),other,false);
    check(eglDestroyContext(shared.display(),other),"unrelated destroy");
    check(shared.makeCurrentSurfaceless()&&shaderProofPendingPrograms().size()==2,"unrelated save preserves owner preload");
    const EGLContext child=shared.createContext(shared.rootContext(),"shared proof");
    check(eglMakeCurrent(shared.display(),EGL_NO_SURFACE,EGL_NO_SURFACE,child),"shared current");
    ShaderProgram used;used.create(kVertex,kRed,ShaderProgram::Clips::Ignore);
    check(std::ranges::find(pending,used.id())!=pending.end(),"one preloaded program adopted");
    const GLuint unused=pending[0]==used.id()?pending[1]:pending[0];
    check(glIsProgram(unused),"unadopted program live before first frame");
    ShaderProgram::saveUsedForPreload();
    check(shaderProofPendingPrograms().empty(),"preload map cleared");
    const bool unusedAlive=glIsProgram(unused);
    check(glIsProgram(used.id()),"adopted program remains live");
    std::cout<<"SHADERPROOF unadopted_live_after_first_frame="<<unusedAlive<<" adopted_live=1\n";
    used.destroy();
    check(eglMakeCurrent(shared.display(),EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT),"shared unbind");
    ShaderProgram::unregisterPreloadContext(shared.display(),child,false);
    check(eglDestroyContext(shared.display(),child),"shared destroy");
    shared.recreateRootContext();
    check(shared.makeCurrentSurfaceless(),"new root after first frame");
    list(dir,"dot-reset-proof",files);
    shared.preloadPrograms("dot-reset-proof",[&]{++starts;});
    check(starts==2&&shared.makeCurrentSurfaceless()&&shaderProofPendingPrograms().size()==2,"second preload");
    shared.recreateRootContext();
    check(shared.makeCurrentSurfaceless(),"root after pre-first-frame recreation");
    const auto staleCount=shaderProofPendingPrograms().size();
    ShaderProgram after;after.create(kVertex,kRed,ShaderProgram::Clips::Ignore);
    const bool valid=glIsProgram(after.id());
    std::cout<<"SHADERPROOF pending_after_root_recreate="<<staleCount<<" next_program_valid="<<valid<<"\n";
    if(valid)after.destroy();else after.abandon();
    ShaderProgram::saveUsedForPreload();
    shared.recreateRootContext();
    check(shared.makeCurrentSurfaceless(),"prepare stale-name collision");
    list(dir,"dot-collision-proof",files);
    shared.preloadPrograms("dot-collision-proof",[&]{++starts;});
    check(shared.makeCurrentSurfaceless(),"collision preload current");
    const auto oldNames=shaderProofPendingPrograms();
    check(oldNames.size()==2,"collision preload");
    const GLuint hi=*std::ranges::max_element(oldNames);
    check(hi<1000,"bounded unrelated allocation");
    shared.recreateRootContext();
    check(shared.makeCurrentSurfaceless(),"collision fresh root");
    std::vector<GLuint> unrelated;
    for(GLuint i=0;i<hi;++i) unrelated.push_back(glCreateProgram());
    ShaderProgram collision;
    collision.create(kVertex,kRed,ShaderProgram::Clips::Ignore);
    GLint linked=0;
    glGetProgramiv(collision.id(),GL_LINK_STATUS,&linked);
    check(linked&&std::ranges::find(unrelated,collision.id())==unrelated.end(),"create must link a fresh program, not adopt an unrelated numeric name");
    collision.destroy();
    for(const auto id:unrelated) glDeleteProgram(id);
    ShaderProgram::saveUsedForPreload();
    shared.cleanup();
    check(!unusedAlive&&staleCount==0&&valid,"fixed group lifetime");
    if (std::getenv("ANDROMEDA_SPARE_PRELOAD_PROOF")) {
      for (const bool enabled : {false, true}) {
        GlSharedContext spare;
        const std::string app = enabled ? "dot-spare-on" : "dot-spare-off";
        list(dir, app, files);
        std::exception_ptr failure;
        int readyCount = 0;
        const auto start = std::chrono::steady_clock::now();
        std::thread init([&] {
          try {
            spare.initializeSurfaceless(false);
            check(!spare.hasSharedContext(), "spare setup creates no shared root");
            spare.preloadPrograms(app, [&] { ++readyCount; }, enabled);
            check(eglGetCurrentContext() == EGL_NO_CONTEXT, "startup worker unbound");
          } catch (...) {
            failure = std::current_exception();
          }
        });
        init.join();
        if (failure) std::rethrow_exception(failure);
        const auto workerMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        check(readyCount == 1 && !spare.hasSharedContext(), "ready once without a shared root");
        check(eglBindAPI(EGL_OPENGL_ES_API), "main EGL API");
        const EGLContext render = spare.createContext(EGL_NO_CONTEXT, "unshared spare handoff");
        check(eglMakeCurrent(spare.display(), EGL_NO_SURFACE, EGL_NO_SURFACE, render), "spare handed to render thread");
        const auto readyPrograms = shaderProofPendingPrograms();
        check(readyPrograms.size() == (enabled ? 2U : 0U), "spare mode controls cached programs");
        const auto shaderStart = std::chrono::steady_clock::now();
        ShaderProgram program;
        program.create(kVertex, kRed, ShaderProgram::Clips::Ignore);
        const auto createMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - shaderStart).count();
        GLint linked = 0;
        glGetProgramiv(program.id(), GL_LINK_STATUS, &linked);
        check(linked, "spare program linked");
        if (enabled) {
          check(std::ranges::find(readyPrograms, program.id()) != readyPrograms.end(), "adopt from the handed-off exact context");
          const GLuint other = readyPrograms[0] == program.id() ? readyPrograms[1] : readyPrograms[0];
          ShaderProgram::saveUsedForPreload();
          check(!glIsProgram(other) && glIsProgram(program.id()) && shaderProofPendingPrograms().empty(),
                "unused spare program freed, adopted stays live");
        }
        program.destroy();
        check(eglMakeCurrent(spare.display(), EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT), "render unbind");
        ShaderProgram::unregisterPreloadContext(spare.display(), render, true);
        check(eglDestroyContext(spare.display(), render), "render context destroy");
        spare.cleanup();
        std::cout << "SPARE_PRELOAD enabled=" << enabled << " shared_root=0 pending=" << readyPrograms.size()
                  << " worker_ms=" << workerMs << " create_ms=" << createMs << '\n';
      }
      std::cout << "SPARE_PRELOAD_CONTEXT_HANDOFF_PASS\n";
    }
    std::cout<<"SHADERPROOF fixed live-group lifetime and collision controls\n";
    return 0;
  }catch(const std::exception& e){std::cerr<<"shader proof: "<<e.what()<<'\n';return 1;}
}
