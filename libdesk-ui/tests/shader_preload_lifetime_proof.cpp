#include "render/core/shader_program.h"
#include "render/gl_shared_context.h"

#include <GLES3/gl3.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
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
    shared.recreateRootContext();
    check(shared.makeCurrentSurfaceless(),"new root after first frame");
    list(dir,"dot-reset-proof",files);
    shared.preloadPrograms("dot-reset-proof",[&]{++starts;});
    check(starts==2&&shaderProofPendingPrograms().size()==2,"second preload");
    shared.recreateRootContext();
    check(shared.makeCurrentSurfaceless(),"root after pre-first-frame recreation");
    const auto staleCount=shaderProofPendingPrograms().size();
    ShaderProgram after;after.create(kVertex,kRed,ShaderProgram::Clips::Ignore);
    const bool valid=glIsProgram(after.id());
    std::cout<<"SHADERPROOF pending_after_root_recreate="<<staleCount<<" next_program_valid="<<valid<<"\n";
    if(valid)after.destroy();else after.abandon();
    ShaderProgram::saveUsedForPreload();
    shared.cleanup();
    const bool fixed=std::getenv("ANDROMEDA_SHADER_EXPECT_FIXED")!=nullptr;
    check(fixed?(!unusedAlive&&staleCount==0&&valid):(unusedAlive&&staleCount==2&&!valid),
          "expected preloaded-program lifetime observation not reproduced");
    std::cout<<(fixed?"SHADERPROOF fixed lifetime exact":"SHADERPROOF BASELINE REPRODUCED both lifetime defects")<<'\n';
    return 0;
  }catch(const std::exception& e){std::cerr<<"shader proof: "<<e.what()<<'\n';return 1;}
}
