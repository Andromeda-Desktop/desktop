#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/core/texture_manager.h"
#include "render/scene/image_node.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "render/scene/text_node.h"
#include "render/core/thumbnail_service.h"
#include "ui/files/file_cells.h"
#include "ui/controls/virtual_grid_view.h"
#include "ui/controls/scroll_view.h"
#include "core/files/file_info.h"

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <functional>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <time.h>
#include <cerrno>
#include <cstring>
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <thread>
#include <vector>

// Diagnostic-only symbol from the paired ImageProgram build; no production interface.
std::uint64_t imageStateProofDrawCount() noexcept;
void imageStateProofSetMode(int mode) noexcept;
void virtualGridProofSetMode(bool enabled) noexcept;
std::uint64_t virtualGridProofLayouts() noexcept;
std::uint64_t virtualGridProofSkipped() noexcept;

namespace {
using Clock = std::chrono::steady_clock;
using Gen = void (*)(GLsizei, GLuint*);
using Delete = void (*)(GLsizei, const GLuint*);
using Begin = void (*)(GLenum, GLuint);
using End = void (*)(GLenum);
using Result = void (*)(GLuint, GLenum, std::uint64_t*);
constexpr GLenum kElapsed = 0x88bf;
constexpr GLenum kResult = 0x8866;
constexpr GLenum kDisjoint = 0x8fbb;

void require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}
double threadMs() {
  timespec ts{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return static_cast<double>(ts.tv_sec) * 1000.0 + static_cast<double>(ts.tv_nsec) * 1e-6;
}
double wallMs() {
  return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count();
}
double percentile(std::vector<double> values, double p) {
  require(!values.empty(), "empty measurements");
  std::sort(values.begin(), values.end());
  return values[static_cast<std::size_t>(p * static_cast<double>(values.size() - 1))];
}

struct TimerQuery {
  Gen gen = reinterpret_cast<Gen>(eglGetProcAddress("glGenQueriesEXT"));
  Delete del = reinterpret_cast<Delete>(eglGetProcAddress("glDeleteQueriesEXT"));
  Begin begin = reinterpret_cast<Begin>(eglGetProcAddress("glBeginQueryEXT"));
  End end = reinterpret_cast<End>(eglGetProcAddress("glEndQueryEXT"));
  Result result = reinterpret_cast<Result>(eglGetProcAddress("glGetQueryObjectui64vEXT"));
  GLuint id = 0;
  TimerQuery() {
    require(gen && del && begin && end && result, "GPU timer entry points unavailable");
    gen(1, &id);
    require(id != 0 && glGetError() == GL_NO_ERROR, "GPU timer creation failed");
  }
  ~TimerQuery() { if (id && del) del(1, &id); }
  void start() {
    begin(kElapsed, id);
    require(glGetError() == GL_NO_ERROR, "GPU timer begin failed");
  }
  double stop() {
    end(kElapsed);
    require(glGetError() == GL_NO_ERROR, "GPU timer end failed");
    glFinish();
    std::uint64_t ns = 0;
    result(id, kResult, &ns);
    GLint disjoint = 0;
    glGetIntegerv(kDisjoint, &disjoint);
    require(glGetError() == GL_NO_ERROR, "GPU timer read failed");
    return (disjoint || ns == 0) ? -1.0 : static_cast<double>(ns) * 1e-6;
  }
};

RectNode* rect(Node& parent, float x, float y, float w, float h, Color col) {
  auto r = std::make_unique<RectNode>();
  r->setPosition(x, y);
  r->setSize(w, h);
  RoundedRectStyle style;
  style.fill = col;
  style.radius = Radii{0.0F};
  r->setStyle(style);
  return static_cast<RectNode*>(parent.addChild(std::move(r)));
}

struct VirtualFileAdapter final : VirtualGridAdapter {
  Renderer& renderer;
  ThumbnailService& service;
  int icon,targetPx;
  std::vector<std::shared_ptr<const FileInfo>> entries;
  std::vector<std::string> keys;
  std::size_t creations=0,binds=0;
  VirtualFileAdapter(Renderer& r,ThumbnailService& service_,int icon_,int px,std::vector<std::string> keys_)
    :renderer(r),service(service_),icon(icon_),targetPx(px),keys(std::move(keys_)){
    for(const auto& key:keys){
      auto info=std::make_shared<FileInfo>();info->name=key;info->contentType="image/png";entries.push_back(std::move(info));
    }
  }
  ~VirtualFileAdapter() override {for(const auto& key:keys)service.release(key,targetPx);}
  std::size_t itemCount() const override {return entries.size();}
  std::unique_ptr<Node> createTile() override {++creations;return std::make_unique<FileIconCell>(1.0F);}
  std::uint64_t itemKey(std::size_t index) const override {return index+1;}
  FileCellState state(std::size_t i,bool selected,bool hovered) const {
    FileCellState a;a.path=keys[i];a.thumbnails=&service;a.iconSize=static_cast<float>(icon);
    a.selected=selected;a.hovered=hovered;a.ghost=i%19==0;return a;
  }
  void bindTile(Node& node,std::size_t i,bool selected,bool hovered) override {
    ++binds;auto& tile=static_cast<FileIconCell&>(node);auto a=state(i,selected,hovered);
    tile.bind(renderer,*entries[i],tile.width(),tile.height(),a);
    tile.shown.set(entries[i],std::move(a),tile.width(),tile.height());
  }
  bool tileShows(const Node& node,std::size_t i,bool selected,bool hovered) const override {
    const auto& tile=static_cast<const FileIconCell&>(node);
    return tile.shown.matches(entries[i],state(i,selected,hovered),tile.width(),tile.height());
  }
};

struct Scene {
  // Before the root: retained FileIcon cells release their owners before the service dies.
  std::unique_ptr<ThumbnailService> thumbnailService;
  std::unique_ptr<VirtualFileAdapter> virtualAdapter;
  VirtualGridView* grid=nullptr;
  Node root;
  Node* viewport = nullptr;
  Node* content = nullptr;
  RectNode* marker = nullptr;
  std::vector<ImageNode*> images;
  std::vector<TextureHandle> textures;
  int icon = 64;
  float scale = 1.0F;
  int logicalHeight = 1080;
  int columns = 0;
  int rows = 0;
  int totalImages = 0;
  std::string kind;
  Scene(RenderContext& context, int icon_, float scale_, int logicalHeight_, std::string_view kind_, Renderer* realFileRenderer = nullptr)
      : icon(icon_), scale(scale_), logicalHeight(logicalHeight_), kind(kind_) {
    root.setSize(1920, static_cast<float>(logicalHeight));
    rect(root, 0, 0, 1920, static_cast<float>(logicalHeight), {0.10F,0.12F,0.15F,1});
    rect(root, 0, 0, 150, static_cast<float>(logicalHeight), {0.14F,0.17F,0.22F,1});
    rect(root, 150, 0, 1770, 72, {0.17F,0.19F,0.23F,1});

    auto v = std::make_unique<Node>();
    v->setPosition(160, 80);
    v->setSize(1600, static_cast<float>(logicalHeight) - 120.0F);
    v->setClipChildren(true);
    viewport = root.addChild(std::move(v));

    auto c = std::make_unique<Node>();
    c->setSize(1600, static_cast<float>(logicalHeight) * 2.0F);
    // All children are within the cell (including the caption/shadow allowance).
    // This is a synthetic retained grid, not Files' actual virtual-grid layout engine.
    c->setPaintContained(true);
    content = viewport->addChild(std::move(c));

    if (realFileRenderer != nullptr) {
      require(kind != "churn", "real FileIconCell material churn not represented");
      const float cellW = FileIconCell::cellWidth(static_cast<float>(icon), 1.0F);
      const float cellH = FileIconCell::cellHeight(static_cast<float>(icon), 1.0F);
      constexpr float gap = 8.0F;
      columns = static_cast<int>(std::floor((1600.0F + gap) / (cellW + gap)));
      rows = static_cast<int>(std::ceil((static_cast<float>(logicalHeight) - 120.0F) / (cellH + gap))) + 3;
      const bool virtualGrid=std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_VIRTUAL_GRID")!=nullptr;
      totalImages = columns * rows * (virtualGrid?2:1);
      // Inject deterministic decoded pixels via the production service's existing Resolver hook.
      // No real user files, no codec benchmark, and no change to FileIconCell/FileIcon.
      thumbnailService = std::make_unique<ThumbnailService>([](const std::string& key, int px) {
        const auto seed = std::hash<std::string>{}(key);
        constexpr std::array<float, 6> aspect{1, 4.0F/3, 3.0F/2, 16.0F/9, 3.0F/4, 9.0F/16};
        const float a = aspect[seed % aspect.size()];
        const int w = a >= 1 ? px : std::max(1, static_cast<int>(std::lround(px*a)));
        const int h = a <= 1 ? px : std::max(1, static_cast<int>(std::lround(px/a)));
        std::mt19937 rng(static_cast<unsigned>(seed));
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w)*h*4);
        for(std::size_t p=0;p<rgba.size();p+=4){
          rgba[p]=static_cast<std::uint8_t>(rng());rgba[p+1]=static_cast<std::uint8_t>(rng());
          rgba[p+2]=static_cast<std::uint8_t>(rng());rgba[p+3]=255;
        }
        return std::optional<thumbnail_pipeline::Pixels>(thumbnail_pipeline::Pixels{
          .rgba=std::move(rgba),.width=w,.height=h});
      },1);
      const int targetPx=static_cast<int>(std::ceil(icon*realFileRenderer->renderScale()));
      std::vector<std::string> keys;
      for(int i=0;i<totalImages;++i){
        keys.push_back("synthetic-cell-"+std::to_string(i)+".png");
        (void)thumbnailService->acquire(keys.back(),targetPx);
      }
      const auto deadline=Clock::now()+std::chrono::seconds(8);
      for(;;){
        (void)thumbnailService->uploadPending(context.textureManager());
        if(std::all_of(keys.begin(),keys.end(),[&](const auto& k){return thumbnailService->peek(k,targetPx).valid();}))break;
        require(Clock::now()<deadline,"production thumbnail service prewarm failed");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      if(virtualGrid){
        virtualAdapter=std::make_unique<VirtualFileAdapter>(*realFileRenderer,*thumbnailService,icon,targetPx,std::move(keys));
        auto g=std::make_unique<VirtualGridView>();
        g->setSize(1600,static_cast<float>(logicalHeight)-120);
        g->setColumns(0);g->setMinCellWidth(cellW);g->setFixedCellWidth(true);
        g->setCellHeight(cellH);g->setSquareCells(false);g->setColumnGap(gap);g->setRowGap(gap);
        g->setOverscanRows(1);g->setScale(scale);g->setAdapter(virtualAdapter.get());
        grid=static_cast<VirtualGridView*>(viewport->addChild(std::move(g)));
        marker=rect(root,20,52,80,4,{0.45F,0.61F,0.85F,1});
        std::printf("VIRTUAL FILE ITEMS icon=%d logical=%d scale=%.1f\n",icon,totalImages,scale);
        return;
      }
      for(int i=0;i<totalImages;++i){
        const auto& key=keys[static_cast<std::size_t>(i)];
        auto cell=std::make_unique<FileIconCell>(1.0F);
        FileInfo info; info.name=key; info.contentType="image/png";
        FileCellState state; state.path=key; state.thumbnails=thumbnailService.get();
        state.iconSize=static_cast<float>(icon); state.selected=(i%17==0); state.ghost=(i%19==0);
        cell->bind(*realFileRenderer,info,cellW,cellH,state);
        cell->setPosition(static_cast<float>(i%columns)*(cellW+gap),static_cast<float>(i/columns)*(cellH+gap));
        content->addChild(std::move(cell));
        thumbnailService->release(key,targetPx); // FileIcon owns the remaining acquisition
      }
      marker=rect(root,20,52,80,4,{0.45F,0.61F,0.85F,1});
      std::printf("PRODUCTION FILE CELLS icon=%d total=%d scale=%.1f\n",icon,totalImages,scale);
      return;
    }

    const float cellW = static_cast<float>(icon + 32);
    const float cellH = static_cast<float>(icon + 48);
    const float gap = 8;
    columns = static_cast<int>(std::floor((1600.0F + gap) / (cellW + gap)));
    rows = static_cast<int>(std::ceil((static_cast<float>(logicalHeight) - 120.0F) / (cellH + gap))) + 3;
    totalImages = columns * rows;
    std::mt19937 rng(8119 + static_cast<unsigned>(icon));
    constexpr std::array<float, 6> aspects{1, 4.0F/3, 3.0F/2, 16.0F/9, 3.0F/4, 9.0F/16};
    // Independent mixed-aspect thumbnail uploads, generated and retained identically in both modes.
    textures.reserve(static_cast<std::size_t>(totalImages));
    for (int i = 0; i < totalImages; ++i) {
      const float aspect = aspects[static_cast<std::size_t>(i) % aspects.size()];
      const int pixels = static_cast<int>(std::lround(static_cast<float>(icon) * scale));
      const int w = aspect >= 1 ? pixels : std::max(1, static_cast<int>(std::lround(pixels * aspect)));
      const int h = aspect <= 1 ? pixels : std::max(1, static_cast<int>(std::lround(pixels / aspect)));
      std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
      for (std::size_t p = 0; p < rgba.size(); p += 4) {
        rgba[p] = static_cast<std::uint8_t>(rng());
        rgba[p + 1] = static_cast<std::uint8_t>(rng());
        rgba[p + 2] = static_cast<std::uint8_t>(rng());
        rgba[p + 3] = 255;
      }
      auto tex = context.textureManager().loadFromRgba(rgba.data(), w, h);
      require(tex.valid(), "thumbnail upload failed");
      textures.push_back(tex);
      auto cell = std::make_unique<Node>();
      cell->setPosition(static_cast<float>(i % columns) * (cellW + gap), static_cast<float>(i / columns) * (cellH + gap));
      cell->setSize(cellW, cellH);
      auto* cellPtr = content->addChild(std::move(cell));
      auto image = std::make_unique<ImageNode>();
      float imageW = static_cast<float>(icon);
      float imageH = std::round(imageW / aspect);
      const float limitH = 52.0F * static_cast<float>(icon) / 64.0F;
      if (imageH > limitH) {
        imageH = limitH;
        imageW = std::round(imageH * aspect);
      }
      image->setPosition(std::round((cellW - imageW) * 0.5F), std::round(static_cast<float>(icon) - imageH));
      image->setSize(std::round(imageW * scale) / scale, std::round(imageH * scale) / scale);
      image->setTextureId(tex.id);
      image->setTextureSize(tex.width, tex.height);
      image->setFitMode(ImageFitMode::Contain);
      image->setRadius(4.0F * static_cast<float>(icon) / 64.0F);
      image->setBorder({0,0,0,0.20F}, 0.5F * static_cast<float>(icon) / 64.0F);
      images.push_back(static_cast<ImageNode*>(cellPtr->addChild(std::move(image))));
      auto text = std::make_unique<TextNode>();
      text->setPosition(6, static_cast<float>(icon) + 7);
      text->setFontSize(12);
      text->setColor({0.88F,0.89F,0.90F,1});
      text->setText("Photo " + std::to_string(i + 1));
      cellPtr->addChild(std::move(text));
    }
    marker = rect(root, 20, 52, 80, 4, {0.45F,0.61F,0.85F,1});
  }

  void step(int frame) {
    if (kind == "small") {
      marker->setPosition(20 + static_cast<float>(frame % 4), 52);
      return;
    }
    if(grid){
      grid->scrollView().setScrollOffset(static_cast<float>(frame%28)*42.0F);
      if(!std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_GRID_SCROLL_ONLY")) grid->setSelectedIndex(static_cast<std::size_t>(frame%totalImages),false);
      return;
    }
    content->setTranslation(0, -static_cast<float>(frame % 28) * 2.0F);
    if (kind == "churn") {
      for (std::size_t i = 0; i < images.size(); ++i) {
        const auto index = static_cast<unsigned>(i) + static_cast<unsigned>(frame);
        const float k = static_cast<float>(index % 113) / 113.0F;
        auto* image = images[i];
        image->setOpacity(0.6F + k * 0.4F);
        image->setRadius(3.0F + k);
        image->setBorder({k,0.3F,1-k,0.7F},0.5F+k);
        image->setTint({k,1-k,0.8F,0.9F});
        image->setMonochromeTint(index % 2 != 0);
        image->setAlphaMaskTint(index % 3 != 0);
        ImageScrim scrim;
        scrim.enabled = index % 2 != 0;
        scrim.direction = index % 3 != 0 ? GradientDirection::Horizontal : GradientDirection::Vertical;
        for (int j = 0; j < 4; ++j) {
          scrim.stops[static_cast<std::size_t>(j)] = {static_cast<float>(j)/3,{k,1-k,0.1F*static_cast<float>(j),0.3F+k*0.5F}};
        }
        image->setScrim(scrim);
        image->setPremultiplied(index % 5 == 0);
        image->setFitMode(static_cast<ImageFitMode>(index % 3));
      }
    }
  }

  void unload(RenderContext& context) {
    if(thumbnailService){
      (void)root.removeChild(viewport); // destroy cells while their service and current context exist
      viewport=nullptr;content=nullptr;grid=nullptr;
      if(virtualAdapter){
        require(virtualAdapter->binds>virtualAdapter->creations&&virtualAdapter->creations<virtualAdapter->itemCount(),"virtual pool did not recycle");
        std::printf("VIRTUAL FILE POOL created=%zu binds=%zu logical=%zu\n",virtualAdapter->creations,virtualAdapter->binds,virtualAdapter->itemCount());
        virtualAdapter.reset();
      }
      thumbnailService.reset();
    }
    for (auto& texture : textures) context.textureManager().unload(texture);
  }
};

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
void runPaired(RenderContext& context,float scale,int height,const char* onlyScene) {
  TimerQuery query;
  OwnPmu pmu;
  const std::array<const char*,3> names{"old","cache","lite"};
  const bool realCells=std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_FILE_CELLS")!=nullptr;
  const bool gridFast=std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_GRID_FAST")!=nullptr;
  const bool countDraws=std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_COUNT")!=nullptr;
  const char* phaseEnv=std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_ARM_PHASE");
  const int armPhase=phaseEnv?std::atoi(phaseEnv):0;
  require(armPhase>=0&&armPhase<3,"paired arm phase must be 0, 1 or 2");
  std::printf("GRID_ARM_PHASE %d\n",armPhase);
  for(int icon:{48,64,128})for(std::string_view kind:{"scroll","churn","small","full"}){
    if(kind!="scroll"&&icon!=64)continue;
    if(realCells&&(kind=="churn"||icon!=64))continue;
    if(onlyScene&&kind!=std::string_view(onlyScene))continue;
    std::array<std::unique_ptr<RenderTarget>,3> targets;
    std::array<std::unique_ptr<Scene>,3> scenes;
    for(int arm=0;arm<3;++arm){
      auto k=static_cast<std::size_t>(arm);
      targets[k]=std::make_unique<RenderTarget>();auto& t=*targets[k];
      t.createOffscreen(context);t.setContentScale(scale);t.setLogicalSize(1920,static_cast<std::uint32_t>(height));
      t.resize(static_cast<std::uint32_t>(std::lround(1920.0F*scale)),static_cast<std::uint32_t>(std::lround(static_cast<float>(height)*scale)));
      require(t.isReady()&&context.makeCurrent(t),"paired target");
      virtualGridProofSetMode(gridFast&&arm==1);
      scenes[k]=std::make_unique<Scene>(context,icon,scale,height,kind,realCells?&t.renderer():nullptr);
      t.forgetPixels();scenes[k]->root.layout(t.renderer());imageStateProofSetMode(gridFast?1:arm);
      require(context.renderScene(t,&scenes[k]->root),"paired initial frame");scenes[k]->root.clearDirty();glFinish();
    }
    struct FrameSample { int frame, arm, order; double layout, submit, finish, gpu, layoutInstructions, layoutCycles, renderInstructions, renderCycles; std::uint64_t layouts, skips; };
    std::vector<FrameSample> frameSamples;
    const bool traceFrames=std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_FRAME_TRACE")!=nullptr;
    if(traceFrames)frameSamples.reserve(48*3);
    std::array<std::vector<double>,3> cpu,layoutCpu,totalCpu,layoutInstructions,fullInstructions,finish,gpu,instructions,cycles;
    std::array<std::uint64_t,3> gridLayouts{},gridSkips{};
    std::array<std::vector<double>,2> pairedTotalRatio;
    std::array<std::uint64_t,3> draws{};
    std::array<std::vector<double>,2> pairedRatio;
    for(int f=0;f<48;++f){
      std::array<double,3> c{},total{};
      for(int j=0;j<3;++j){
        int arm=(f+j+armPhase)%3;auto k=static_cast<std::size_t>(arm);
        auto& t=*targets[k];auto& scene=*scenes[k];
        require(context.makeCurrent(t),"paired layout bind");
        virtualGridProofSetMode(gridFast&&arm==1);
        const auto beforeLayouts=virtualGridProofLayouts(),beforeSkips=virtualGridProofSkipped();
        pmu.start();const double layout0=threadMs();scene.step(f+1);
        if(gridFast){
          // Match Surface::preparePendingFrame rather than forcing a full root layout every frame.
          const bool needsRootLayout=scene.root.layoutDirty();
          if(needsRootLayout)scene.root.layout(t.renderer());
          if(scene.root.localLayoutPending())scene.root.layoutLocalPending(t.renderer());
          if(needsRootLayout)scene.root.clearLayoutDirty();
        }else scene.root.layout(t.renderer());
        const double layout=threadMs()-layout0;
        const auto layoutWork=pmu.stop();
        const auto layouts=virtualGridProofLayouts()-beforeLayouts,skips=virtualGridProofSkipped()-beforeSkips;
        gridLayouts[k]+=layouts;gridSkips[k]+=skips;
        if(kind=="full")t.forgetPixels();
        require(context.makeCurrent(t),"paired bind");glFinish();imageStateProofSetMode(gridFast?1:arm);
        const auto startDraws=imageStateProofDrawCount();
        query.start();pmu.start();const auto w0=wallMs(),cpuStart=threadMs();
        bool drawn=context.renderScene(t,&scene.root);
        auto submit=threadMs()-cpuStart;auto work=pmu.stop();auto elapsed=query.stop();auto end=wallMs()-w0;
        require(drawn,"paired render missed update");scene.root.clearDirty();
        if(traceFrames)frameSamples.push_back({f,arm,j,layout,submit,end,elapsed,layoutWork[0],layoutWork[1],work[0],work[1],layouts,skips});
        if(f>=12)draws[k]+=imageStateProofDrawCount()-startDraws;
        if(f>=12){cpu[k].push_back(submit);layoutCpu[k].push_back(layout);totalCpu[k].push_back(layout+submit);finish[k].push_back(end);gpu[k].push_back(elapsed);if(work[0]>0){instructions[k].push_back(work[0]);cycles[k].push_back(work[1]);if(layoutWork[0]>0){layoutInstructions[k].push_back(layoutWork[0]);fullInstructions[k].push_back(layoutWork[0]+work[0]);}}c[k]=submit;total[k]=layout+submit;}
      }
      if(f>=12){require(c[0]>0,"invalid CPU sample");for(int arm=1;arm<3;++arm){pairedRatio[static_cast<std::size_t>(arm-1)].push_back(c[static_cast<std::size_t>(arm)]/c[0]);pairedTotalRatio[static_cast<std::size_t>(arm-1)].push_back(total[static_cast<std::size_t>(arm)]/total[0]);}}
      if((gridFast&&countDraws)||f==5||f==47){
        std::array<std::vector<std::uint8_t>,3> pixels;
        for(std::size_t k=0;k<3;++k){auto&t=*targets[k];pixels[k].resize(static_cast<std::size_t>(t.bufferWidth())*t.bufferHeight()*4);require(context.readPixels(t,pixels[k]),"paired full pixels");}
        require(pixels[0]==pixels[1]&&pixels[0]==pixels[2],"paired mode switching pixel mismatch");
      }
    }
    for(const auto& v:frameSamples){
      std::printf("GRID_TRACE scale=%.1f frame=%d arm=%s order=%d layout=%.6f submit=%.6f finish=%.6f gpu=%.6f layout_instr=%.0f layout_cycles=%.0f render_instr=%.0f render_cycles=%.0f layouts=%llu skips=%llu\n",scale,v.frame,names[static_cast<std::size_t>(v.arm)],v.order,v.layout,v.submit,v.finish,v.gpu,v.layoutInstructions,v.layoutCycles,v.renderInstructions,v.renderCycles,static_cast<unsigned long long>(v.layouts),static_cast<unsigned long long>(v.skips));
    }
    for(std::size_t k=0;k<3;++k){
      const bool valid= instructions[k].size()==cpu[k].size();
      std::printf("paired scale=%.1f icon=%d scene=%.*s arm=%s n=%zu cpu=%.4f/%.4f finish=%.4f/%.4f gpu=%.4f/%.4f instructions=%.0f cycles=%.0f ratio=%.3f/%.3f\n",
       scale,icon,static_cast<int>(kind.size()),kind.data(),names[k],cpu[k].size(),percentile(cpu[k],.5),percentile(cpu[k],.95),percentile(finish[k],.5),percentile(finish[k],.95),percentile(gpu[k],.5),percentile(gpu[k],.95),
       valid?percentile(instructions[k],.5):-1.0,valid?percentile(cycles[k],.5):-1.0,k?percentile(pairedRatio[k-1],.5):1.0,k?percentile(pairedRatio[k-1],.95):1.0);
      std::printf("paired layout/full-cpu scale=%.1f arm=%s layout=%.4f/%.4f total=%.4f/%.4f ratio=%.3f/%.3f layout-instructions=%.0f full-instructions=%.0f grid-layouts=%llu skips=%llu\n",scale,names[k],percentile(layoutCpu[k],.5),percentile(layoutCpu[k],.95),percentile(totalCpu[k],.5),percentile(totalCpu[k],.95),k?percentile(pairedTotalRatio[k-1],.5):1.0,k?percentile(pairedTotalRatio[k-1],.95):1.0,layoutInstructions[k].size()==cpu[k].size()?percentile(layoutInstructions[k],.5):-1.0,fullInstructions[k].size()==cpu[k].size()?percentile(fullInstructions[k],.5):-1.0,static_cast<unsigned long long>(gridLayouts[k]),static_cast<unsigned long long>(gridSkips[k]));
      require(context.makeCurrent(*targets[k]),"paired teardown");scenes[k]->unload(context);
    }
    if(countDraws){
      if(!gridFast)require(draws[0]==draws[1]&&draws[0]==draws[2],"direct draw incidence changed");
      if(kind!="small")require(draws[0]>0,"no direct image draw incidence");
      std::printf("DIRECT IMAGE DRAWS old=%llu cache=%llu lite=%llu\n",
        static_cast<unsigned long long>(draws[0]),static_cast<unsigned long long>(draws[1]),static_cast<unsigned long long>(draws[2]));
    }
    virtualGridProofSetMode(false);
    if(gridFast&&std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_GRID_SCROLL_ONLY")) require(gridSkips[1]>0&&gridSkips[0]==0&&gridSkips[2]==0,"same-range bypass not exercised");
    imageStateProofSetMode(-1);
    std::printf("PAIRED SAME-PROCESS EXACT PIXEL PASS scale=%.1f icon=%d scene=%.*s\n",scale,icon,static_cast<int>(kind.size()),kind.data());
  }
}
} // namespace

int main() {
  try {
    const bool count = std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_COUNT") != nullptr;
    const char* onlyScale = std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_SCALE");
    const char* onlyScene = std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_SCENE");
    require(!onlyScale || std::string_view(onlyScale) == "1.0" || std::string_view(onlyScale) == "1.5", "unsupported scale selection");
    require(!onlyScene || std::string_view(onlyScene) == "scroll" || std::string_view(onlyScene) == "churn" || std::string_view(onlyScene) == "small" || std::string_view(onlyScene) == "full", "unsupported scene selection");
    std::ofstream samples;
    if (const char* path = std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_SAMPLES"); path != nullptr) {
      samples.open(path, std::ios::trunc);
      require(samples.is_open(), "raw samples open failed");
      samples << "scale,icon,scene,frame,cpu_ms,finish_ms,gpu_elapsed_ms,direct_draws\n";
    }
    std::ofstream dump;
    if (const char* path = std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_DUMP"); path != nullptr) {
      dump.open(path, std::ios::binary | std::ios::trunc);
      require(dump.is_open(), "raw diagnostic dump open failed");
    }
    GlSharedContext shared;
    shared.initializeSurfaceless();
    RenderContext context;
    context.initialize(shared);
    for (float scale : {1.0F,1.5F}) {
      if (onlyScale && std::string_view(onlyScale) != (scale == 1 ? "1.0" : "1.5")) continue;
      const int height = scale == 1 ? 1080 : 1200;
      RenderTarget target;
      target.createOffscreen(context);
      target.setContentScale(scale);
      target.setLogicalSize(1920, static_cast<std::uint32_t>(height));
      target.resize(static_cast<std::uint32_t>(std::lround(1920.0F * scale)),
                    static_cast<std::uint32_t>(std::lround(static_cast<float>(height) * scale)));
      require(target.isReady() && context.makeCurrent(target), "offscreen target binding failed");
      const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
      require(renderer, "no renderer");
      const std::string_view gpu(renderer);
      require(gpu.find("Intel") != gpu.npos && (gpu.find("520") != gpu.npos || gpu.find("SKL") != gpu.npos), "HD520 not selected");
      std::printf("renderer=%s pixels=%ux%u\n", renderer, target.bufferWidth(), target.bufferHeight());
      if (std::getenv("ANDROMEDA_IMAGE_STATE_PROOF_PAIRED") != nullptr) {
        runPaired(context,scale,height,onlyScene);
        continue;
      }
      const bool timed = !count && !dump.is_open();
      // Do not let unsupported or disjoint timer queries prevent a separate pixel/count receipt.
      auto query = timed ? std::make_unique<TimerQuery>() : nullptr;
      for (int icon : {48,64,128}) {
        for (std::string_view kind : {"scroll", "churn", "small", "full"}) {
          if (kind != "scroll" && icon != 64) continue;
          if (onlyScene && kind != std::string_view(onlyScene)) continue;
          Scene scene(context, icon, scale, height, kind);
          target.forgetPixels();
          scene.root.layout(target.renderer());
          require(context.renderScene(target, &scene.root), "initial frame failed");
          scene.root.clearDirty();
          glFinish();
          std::vector<double> cpu, finish, gpuTime;
          unsigned partialCount = 0;
          std::uint64_t draws = 0;
          const int frames = (count || dump.is_open()) ? 18 : 42;
          for (int f = 0; f < frames; ++f) {
            scene.step(f+1);
            scene.root.layout(target.renderer());
            if (kind == "full") target.forgetPixels();
            require(context.makeCurrent(target), "offscreen binding before timing failed");
            glFinish();
            const auto before = imageStateProofDrawCount();
            if (query) query->start();
            const double w0 = wallMs();
            const double c0 = threadMs();
            const bool drawn = context.renderScene(target, &scene.root);
            const double dc = threadMs() - c0;
            const double g = query ? query->stop() : -1.0;
            if (!query) glFinish();
            const double end = wallMs() - w0;
            require(drawn, "scene update did not draw");
            scene.root.clearDirty();
            if (kind != "full") {
              const auto region = target.damageHistory().regionFor(2, DamageRegion{});
              require(region.has_value(), "missing damage history");
              float area = 0;
              for (const auto& r : region->rects()) area += r.area();
              if (area < static_cast<float>(1920 * height)) ++partialCount;
            }
            if (f >= 12) {
              cpu.push_back(dc);
              finish.push_back(end);
              if (g > 0) gpuTime.push_back(g);
              const auto frameDraws = imageStateProofDrawCount() - before;
              draws += frameDraws;
              if (samples.is_open()) {
                samples << scale << ',' << icon << ',' << kind << ',' << f << ',' << dc << ',' << end << ',' << g << ',' << frameDraws << '\n';
                require(samples.good(), "raw timing write failed");
              }
            }
            // Untimed raw samples: compare complete buffers against the same binary in the other mode.
            if (dump.is_open() && (f == 5 || f == frames - 1)) {
              std::vector<std::uint8_t> rgba(static_cast<std::size_t>(target.bufferWidth()) * target.bufferHeight() * 4);
              require(context.readPixels(target, rgba), "raw framebuffer readback failed");
              dump.write(reinterpret_cast<const char*>(rgba.data()), static_cast<std::streamsize>(rgba.size()));
              require(dump.good(), "raw framebuffer write failed");
            }
          }
          if (kind != "full") require(partialCount > 0, "fixture produced no partial frames");
          const auto n=cpu.size();
          if (timed) require(gpuTime.size()==n, "GPU query sample missing or disjoint");
          if (count && kind != "small") require(draws>0, "no direct ImageProgram draw observed");
          std::printf("scale=%.1f icon=%d scene=%s images=%d partial=%u n=%zu direct=%llu cpu=%.4f/%.4f finish=%.4f/%.4f gpu_elapsed=%.4f/%.4f\n",
                      scale,icon,scene.kind.c_str(),scene.totalImages,partialCount,n,static_cast<unsigned long long>(draws),
                      percentile(cpu,.5),percentile(cpu,.95),percentile(finish,.5),percentile(finish,.95),timed ? percentile(gpuTime,.5) : -1.0,timed ? percentile(gpuTime,.95) : -1.0);
          require(context.makeCurrent(target), "texture teardown context binding failed");
          scene.unload(context);
        }
      }
      // Query dies before its owning context; target and context are retained across scene arms.
    }
    if (samples.is_open()) {
      samples.close();
      require(!samples.fail(), "raw samples close failed");
    }
    if (dump.is_open()) {
      dump.close();
      require(!dump.fail(), "raw dump close failed");
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
  }
}
