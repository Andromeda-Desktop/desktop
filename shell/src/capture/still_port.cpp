#include "capture/still_port.h"

#include "capture/screenshot_capture.h"
#include "capture/still_layout.h"
#include "capture/still_request.h"
#include "compositors/toplevel_thumbnail_capture.h"
#include "compositors/shell_wayland_connection.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "render/backend/render_backend.h"
#include "render/core/texture_manager.h"
#include "render/render_context.h"

#include <algorithm>
#include <drm/drm_fourcc.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <wayland-client-core.h>

namespace capture {

  namespace {

    constexpr Logger kLog("capture");
    // wp_color_manager_v1.transfer_function values.
    constexpr std::uint32_t kTransferGamma22 = 2;
    constexpr std::uint32_t kTransferPq = 11;
    constexpr std::uint32_t kTransferSrgbCurve = 14;
    // The most pixels one main loop turn draws and reads back: its buffers are new memory the kernel hands out in that
    // turn, about 2 ms for every million pixels.
    constexpr int kStripPixels = 1 << 18;

    std::optional<picture::SdrCurve> sdrCurve(std::uint32_t transferFunction) {
      switch (transferFunction) {
      case kTransferGamma22:
        return picture::SdrCurve::Gamma22;
      case kTransferSrgbCurve:
        return picture::SdrCurve::Srgb;
      default:
        return std::nullopt;
      }
    }

    using Done = std::function<void(std::optional<StillFailure>)>;
    using ReadDone = std::function<void(HeldStill::Pictures)>;

    // One composed image of a read: a planned picture with or without the pointer.
    struct Render {
      std::size_t picture = 0;
      bool alternative = false;
      bool pointer = false;
      picture::Layout layout;
    };

    // What every render of a read becomes a part of.
    struct Assembly {
      std::vector<std::string> outputs;
      // Of each picture, as `outputs`.
      std::vector<double> scales;
      std::vector<Render> renders;
      bool cursorVisible = false;
      CursorToggleStatus cursorStatus = CursorToggleStatus::NotCaptured;
    };

    // `differs` says whether a planned picture has a second image with the other pointer setting.
    Assembly assembly(
        const std::vector<PlannedPicture>& plans, bool pointer, bool toggle, CursorToggleStatus status,
        const std::function<bool(const PlannedPicture&)>& differs
    ) {
      Assembly result{.outputs = {}, .scales = {}, .renders = {}, .cursorVisible = pointer, .cursorStatus = status};
      for (std::size_t i = 0; i < plans.size(); ++i) {
        const PlannedPicture& plan = plans[i];
        result.outputs.push_back(plan.output);
        result.scales.push_back(plan.scale);
        const auto render = [&](bool shown, bool alternative) {
          picture::Layout layout = plan.layout;
          if (shown && plan.pointer) {
            layout.layers.push_back(*plan.pointer);
          }
          result.renders.push_back(
              {.picture = i, .alternative = alternative, .pointer = shown, .layout = std::move(layout)}
          );
        };
        render(pointer, false);
        if (toggle && differs(plan)) {
          render(!pointer, true);
        }
      }
      return result;
    }

    // `images` go with the renders by index.
    HeldStill::Pictures assemble(const Assembly& parts, std::vector<ScreencopyImage> images) {
      std::vector<Picture> pictures;
      for (std::size_t i = 0; i < parts.outputs.size(); ++i) {
        pictures.push_back({
            .output = parts.outputs[i],
            .image = {
                .image = {},
                .alternative = {},
                .cursorVisible = parts.cursorVisible,
                .cursorStatus = parts.cursorStatus,
                .scale = parts.scales[i],
            },
        });
      }
      for (std::size_t i = 0; i < images.size(); ++i) {
        const Render& render = parts.renders[i];
        ScreenshotImage& image = pictures[render.picture].image;
        if (render.alternative) {
          image.alternative = std::move(images[i]);
        } else {
          image.image = std::move(images[i]);
        }
      }
      return pictures;
    }

    ScreencopyImage emptyImage(const picture::Layout& layout) {
      ScreencopyImage image{.width = layout.width, .height = layout.height, .yInvert = false, .rgba = {}};
      image.rgba.resize(static_cast<std::size_t>(layout.width) * static_cast<std::size_t>(layout.height) * 4U);
      return image;
    }

    ScreencopyImage composed(
        const picture::Layout& layout, std::span<const picture::Source> sources, std::span<const picture::Pixels> pixels
    ) {
      ScreencopyImage image = emptyImage(layout);
      picture::composeCpu(layout, sources, pixels, image.rgba);
      picture::unpremultiply(image.rgba);
      return image;
    }

    void failLater(const std::shared_ptr<int>& alive, ReadDone done, std::string reason) {
      DeferredCall::callLaterIfAlive(alive, [done = std::move(done), reason = std::move(reason)] {
        done(std::unexpected(reason));
      });
    }

    // A read only mapping of one shared memory buffer of the still.
    struct Mapping {
      void* data = MAP_FAILED;
      std::size_t size = 0;
      Mapping(void* mapped, std::size_t bytes) : data(mapped), size(bytes) {}
      Mapping(Mapping&& other) noexcept : data(std::exchange(other.data, MAP_FAILED)), size(other.size) {}
      Mapping(const Mapping&) = delete;
      Mapping& operator=(const Mapping&) = delete;
      Mapping& operator=(Mapping&&) = delete;
      ~Mapping() {
        if (data != MAP_FAILED) {
          ::munmap(data, size);
        }
      }
    };

    std::optional<picture::PixelOrder> pixelOrder(std::uint32_t format) {
      switch (format) {
      case DRM_FORMAT_XRGB8888:
      case DRM_FORMAT_ARGB8888:
        return picture::PixelOrder::Bgra8;
      case DRM_FORMAT_XBGR8888:
      case DRM_FORMAT_ABGR8888:
        return picture::PixelOrder::Rgba8;
      case DRM_FORMAT_XRGB2101010:
      case DRM_FORMAT_ARGB2101010:
        return picture::PixelOrder::Bgra1010102;
      case DRM_FORMAT_XBGR2101010:
      case DRM_FORMAT_ABGR2101010:
        return picture::PixelOrder::Rgba1010102;
      default:
        return std::nullopt;
      }
    }

    // The buffers of a still, in the order of the sources of its scene.
    std::vector<const StillBuffer*> buffersOf(const Still& still) {
      std::vector<const StillBuffer*> buffers;
      for (const StillScreen& screen : still.screens) {
        buffers.push_back(&screen.buffer);
      }
      for (const StillWindow& window : still.windows) {
        buffers.push_back(&window.buffer);
      }
      if (still.pointer) {
        buffers.push_back(&still.pointer->buffer);
      }
      return buffers;
    }

    class CompositorStill final : public HeldStill {
    public:
      CompositorStill(
          ShellWaylandConnection& wayland, std::function<RenderContext*()> renderContext, FenceWatch& fences,
          bool& sharedMemory, bool pointer, Done done
      )
          : m_wayland(wayland), m_renderContext(std::move(renderContext)), m_fences(fences),
            m_sharedMemory(sharedMemory), m_pointer(pointer), m_done(std::move(done)) {}

      ~CompositorStill() override {
        for (const std::uint64_t wait : m_waits) {
          m_fences.cancel(wait);
        }
        // Only shutdown ends a still in the middle of a read. A copy that runs finishes first; one still queued never
        // touches the pixels, so nothing here waits for the pool to get to it.
        for (const auto& job : m_jobs) {
          {
            const std::lock_guard lock(job->gate->running);
            job->gate->cancelled = true;
          }
          job->reads.clear();
        }
        releaseBuffers();
      }

      // False on a compositor that holds no stills.
      [[nodiscard]] bool ask() {
        m_askedShared = m_sharedMemory || !canImport();
        dsk_still_v1* still = m_wayland.captureStill(m_pointer, m_askedShared);
        m_request = still == nullptr
            ? nullptr
            : std::make_unique<StillRequest>(
                  still, 0, [this](capture_session::SessionId /*session*/, StillRequest::Result result) {
                    onResult(std::move(result));
                  }
              );
        return m_request != nullptr;
      }

      void addOverlay(wl_surface* surface) override { m_request->addOverlay(surface); }

      [[nodiscard]] HeldView view() const override {
        // The textures lie in the order of the sources; a copy through shared memory has none.
        const auto textureOf = [this](std::size_t source) {
          return source < m_textures.size() ? m_textures[source].id : TextureId{};
        };
        HeldView view;
        for (const Scene::Screen& screen : m_scene.screens) {
          const picture::Source& source = m_scene.sources[screen.source];
          view.screens.push_back({
              .output = screen.name,
              .scale = screen.scale,
              .width = source.width,
              .height = source.height,
              .transform = source.transform,
              // PQ pixels would not show in their own colours.
              .texture = source.encoding == picture::Encoding::Pq ? TextureId{} : textureOf(screen.source),
          });
        }
        for (std::size_t i = 0; i < m_windows.size() && i < m_scene.windows.size(); ++i) {
          HeldView::Window window = m_windows[i];
          window.texture = textureOf(m_scene.windows[i].source);
          view.windows.push_back(std::move(window));
        }
        return view;
      }

      void read(const capture_session::Target& target, bool pointer, bool toggle, ReadDone done) override {
        const auto plans = planPictures(m_scene, target);
        if (!plans) {
          failLater(m_alive, std::move(done), plans.error());
          return;
        }
        // A window's picture has no pointer to show or to hide.
        const bool window = std::holds_alternative<capture_session::WindowTarget>(target);
        Assembly parts = assembly(
            *plans, pointer && !window, toggle,
            toggle && !window ? CursorToggleStatus::Available : CursorToggleStatus::NotCaptured,
            [](const PlannedPicture& plan) { return plan.pointer.has_value(); }
        );
        if (m_askedShared) {
          readOnWorker(std::move(parts), std::move(done));
        } else {
          readOnGpu(std::move(parts), std::move(done));
        }
      }

    private:
      // Held by a worker while it reads the mapped pixels of a job.
      struct CopyGate {
        std::mutex running;
        bool cancelled = false;
      };

      // A band of one render's picture, drawn and read back in a main loop turn of its own.
      struct Strip {
        std::size_t render = 0;
        picture::Layout layout;
      };

      struct GpuJob {
        Assembly parts;
        ReadDone done;
        std::vector<Strip> strips;
        // One for each strip that was drawn so far, in order.
        std::vector<std::unique_ptr<RenderPictureRead>> reads;
        // Strips whose pixels the GPU has not written yet.
        std::size_t waiting = 0;
        std::shared_ptr<CopyGate> gate = std::make_shared<CopyGate>();
      };

      static std::vector<Strip> stripsOf(const std::vector<Render>& renders) {
        std::vector<Strip> strips;
        for (std::size_t i = 0; i < renders.size(); ++i) {
          const picture::Layout& whole = renders[i].layout;
          const int rows = std::max(1, kStripPixels / std::max(1, whole.width));
          for (int top = 0; top < whole.height; top += rows) {
            Strip strip{
                .render = i,
                .layout = {.width = whole.width, .height = std::min(rows, whole.height - top), .layers = {}},
            };
            for (picture::Layer layer : whole.layers) {
              layer.target.y -= top;
              if (layer.target.y < strip.layout.height && layer.target.y + layer.target.height > 0) {
                strip.layout.layers.push_back(layer);
              }
            }
            strips.push_back(std::move(strip));
          }
        }
        return strips;
      }

      [[nodiscard]] bool canImport() const {
        RenderContext* context = m_renderContext();
        return context != nullptr && context->backend().makeCurrentNoSurface() && context->backend().canReadPictures();
      }

      // Every call of `done` may destroy this: it runs a copy, and nothing comes after it.
      void report(std::optional<StillFailure> failure) {
        const Done done = m_done;
        done(std::move(failure));
      }

      void onResult(StillRequest::Result result) {
        if (auto* failed = std::get_if<StillRequest::Failed>(&result)) {
          report(
              StillFailure{
                  .locked = failed->locked, .screenRemoved = failed->screenRemoved, .reason = std::move(failed->reason)
              }
          );
          return;
        }
        const Still& still = std::get<Still>(result);
        if (auto scene = buildScene(still); !scene) {
          report(StillFailure{.reason = std::move(scene.error())});
          return;
        }
        if (!(m_askedShared ? mapBuffers(still) : importBuffers(still))) {
          releaseBuffers();
          if (!m_askedShared) {
            kLog.warn("the driver takes no dmabuf of a held screen; using shared memory");
            m_sharedMemory = true;
            // One still at a time: this one goes before the next.
            m_request.reset();
            if (ask()) {
              return;
            }
          }
          report(StillFailure{.reason = "the held screens could not be read"});
          return;
        }
        report(std::nullopt);
      }

      [[nodiscard]] std::expected<void, std::string> buildScene(const Still& still) {
        m_scene = {};
        m_windows.clear();
        const auto addSource = [this](const StillBuffer& buffer, picture::Alpha alpha) {
          m_scene.sources.push_back({
              .width = static_cast<int>(buffer.width),
              .height = static_cast<int>(buffer.height),
              .alpha = alpha,
          });
          return m_scene.sources.size() - 1;
        };
        for (const StillScreen& screen : still.screens) {
          const auto output = std::ranges::find(m_wayland.outputs(), screen.output, &WaylandOutput::connectorName);
          if (output == m_wayland.outputs().end() || output->logicalWidth <= 0 || output->logicalHeight <= 0) {
            return std::unexpected("the screen " + screen.output + " is not known");
          }
          const std::size_t source = addSource(screen.buffer, picture::Alpha::Opaque);
          m_scene.sources[source].transform = screen.transform;
          if (screen.transferFunction == kTransferPq) {
            const auto curve = sdrCurve(screen.sdrTransfer);
            if (!curve) {
              return std::unexpected("the screen " + screen.output + " has an SDR curve this shell does not know");
            }
            m_scene.sources[source].encoding = picture::Encoding::Pq;
            m_scene.sources[source].sdrWhite = static_cast<float>(screen.sdrWhite);
            m_scene.sources[source].sdrCurve = *curve;
          }
          m_scene.screens.push_back({
              .name = screen.output,
              .logical =
                  {.x = output->logicalX,
                   .y = output->logicalY,
                   .width = output->logicalWidth,
                   .height = output->logicalHeight},
              .scale = screen.scale / 120.0,
              .source = source,
          });
        }
        for (const StillWindow& window : still.windows) {
          m_windows.push_back({
              .identifier = window.identifier,
              .box = window.box,
              .cornerRadius = static_cast<int>(window.cornerRadius),
              .stacking = window.stacking,
              .texture = {},
          });
          m_scene.windows.push_back({
              .identifier = window.identifier,
              .box = window.box,
              .source = addSource(window.buffer, picture::Alpha::Premultiplied),
          });
        }
        if (still.pointer) {
          m_scene.pointer = Scene::Pointer{
              .x = still.pointer->x,
              .y = still.pointer->y,
              .hotspotX = still.pointer->hotspotX,
              .hotspotY = still.pointer->hotspotY,
              .source = addSource(still.pointer->buffer, picture::Alpha::Premultiplied),
          };
        }
        return {};
      }

      [[nodiscard]] bool importBuffers(const Still& still) {
        RenderContext* context = m_renderContext();
        if (context == nullptr || !context->backend().makeCurrentNoSurface()) {
          return false;
        }
        TextureManager& textures = context->backend().textureManager();
        for (const StillBuffer* buffer : buffersOf(still)) {
          if (buffer->planes.empty()) {
            return false;
          }
          std::vector<TextureManager::DmabufPlane> more;
          for (std::size_t i = 1; i < buffer->planes.size(); ++i) {
            more.push_back(
                {.fd = buffer->planes[i].fd.get(),
                 .stride = buffer->planes[i].stride,
                 .offset = buffer->planes[i].offset}
            );
          }
          const TextureHandle texture = textures.importDmabuf({
              .fd = buffer->planes.front().fd.get(),
              .width = static_cast<int>(buffer->width),
              .height = static_cast<int>(buffer->height),
              .fourcc = buffer->format,
              .modifier = buffer->modifier,
              .stride = buffer->planes.front().stride,
              .offset = buffer->planes.front().offset,
              .morePlanes = more,
          });
          if (texture.id == 0) {
            return false;
          }
          m_textures.push_back(texture);
        }
        return true;
      }

      [[nodiscard]] bool mapBuffers(const Still& still) {
        m_maps = std::make_shared<std::vector<Mapping>>();
        for (const StillBuffer* buffer : buffersOf(still)) {
          const auto order = pixelOrder(buffer->format);
          if (buffer->planes.size() != 1 || !order) {
            return false;
          }
          const StillBuffer::Plane& plane = buffer->planes.front();
          const std::size_t size = plane.offset + static_cast<std::size_t>(plane.stride) * buffer->height;
          struct stat info{};
          if (plane.stride < buffer->width * 4U
              || ::fstat(plane.fd.get(), &info) != 0
              || static_cast<std::size_t>(info.st_size) < size) {
            return false;
          }
          void* mapped = ::mmap(nullptr, size, PROT_READ, MAP_SHARED, plane.fd.get(), 0);
          if (mapped == MAP_FAILED) {
            return false;
          }
          m_maps->emplace_back(mapped, size);
          m_pixels.push_back({
              .data = static_cast<const std::uint8_t*>(mapped) + plane.offset,
              .stride = plane.stride,
              .order = *order,
          });
        }
        return true;
      }

      void releaseBuffers() {
        if (RenderContext* context = m_renderContext();
            !m_textures.empty() && context != nullptr && context->backend().makeCurrentNoSurface()) {
          for (TextureHandle& texture : m_textures) {
            context->backend().textureManager().unload(texture);
          }
        }
        m_textures.clear();
        m_pixels.clear();
        m_maps.reset();
      }

      void readOnWorker(Assembly parts, ReadDone done) {
        auto renders = parts.renders;
        BlockingPool::instance().run<std::vector<ScreencopyImage>>(
            m_alive,
            [maps = m_maps, pixels = m_pixels, sources = m_scene.sources, renders = std::move(renders)] {
              std::vector<ScreencopyImage> images;
              for (const Render& render : renders) {
                images.push_back(composed(render.layout, sources, pixels));
              }
              return images;
            },
            [parts = std::move(parts), done = std::move(done)](std::vector<ScreencopyImage> images) {
              done(assemble(parts, std::move(images)));
            }
        );
      }

      void readOnGpu(Assembly parts, ReadDone done) {
        auto job = std::make_shared<GpuJob>();
        job->strips = stripsOf(parts.renders);
        job->waiting = job->strips.size();
        job->parts = std::move(parts);
        job->done = std::move(done);
        m_jobs.push_back(job);
        // The first strip too: this turn already starts the shutter sound.
        drawLater(job);
      }

      void drawLater(const std::shared_ptr<GpuJob>& job) {
        DeferredCall::callLaterIfAlive(m_alive, [this, job] { drawStrip(job); });
      }

      // Draws the job's next strip and leaves the rest to later turns. A job that fails stays until the still ends:
      // waits of its earlier strips still name it.
      void drawStrip(const std::shared_ptr<GpuJob>& job) {
        RenderContext* context = m_renderContext();
        if (context == nullptr || !context->backend().makeCurrentNoSurface()) {
          failLater(m_alive, std::move(job->done), "the graphics card is not ready");
          return;
        }
        std::vector<TextureId> textures;
        for (const TextureHandle& texture : m_textures) {
          textures.push_back(texture.id);
        }
        auto read = context->backend().readPicture(job->strips[job->reads.size()].layout, m_scene.sources, textures);
        if (read == nullptr) {
          failLater(m_alive, std::move(job->done), "the picture is too large for the graphics card");
          return;
        }
        const int fence = read->takeFence();
        job->reads.push_back(std::move(read));
        m_waits.push_back(m_fences.wait(fence, [this, job = job.get()] {
          if (--job->waiting == 0) {
            copyPixels(*job);
          }
        }));
        if (job->reads.size() < job->strips.size()) {
          drawLater(job);
        }
      }

      // Copies the mapped pixels on a worker; the pixel buffers stay with the job on this thread.
      void copyPixels(GpuJob& job) {
        std::vector<std::span<const std::uint8_t>> mapped;
        for (const auto& read : job.reads) {
          mapped.push_back(read->map());
          if (mapped.back().empty()) {
            const ReadDone done = std::move(job.done);
            done(std::unexpected("the picture could not be read back from the graphics card"));
            return;
          }
        }
        std::vector<std::pair<int, int>> sizes;
        for (const Render& render : job.parts.renders) {
          sizes.emplace_back(render.layout.width, render.layout.height);
        }
        // Which picture each strip is a part of.
        std::vector<std::size_t> places;
        for (const Strip& strip : job.strips) {
          places.push_back(strip.render);
        }
        BlockingPool::instance().run<std::vector<ScreencopyImage>>(
            m_alive,
            [mapped = std::move(mapped), places = std::move(places), sizes = std::move(sizes), gate = job.gate] {
              std::vector<ScreencopyImage> images;
              const std::lock_guard lock(gate->running);
              if (gate->cancelled) {
                return images;
              }
              for (const auto& [width, height] : sizes) {
                images.push_back({.width = width, .height = height, .yInvert = false, .rgba = {}});
                images.back().rgba.reserve(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U);
              }
              // The strips of a picture follow each other from its top.
              for (std::size_t i = 0; i < mapped.size(); ++i) {
                auto& rgba = images[places[i]].rgba;
                rgba.insert(rgba.end(), mapped[i].begin(), mapped[i].end());
              }
              for (ScreencopyImage& image : images) {
                picture::unpremultiply(image.rgba);
              }
              return images;
            },
            [this, &job](std::vector<ScreencopyImage> images) {
              HeldStill::Pictures pictures = assemble(job.parts, std::move(images));
              const ReadDone done = std::move(job.done);
              job.reads.clear();
              std::erase_if(m_jobs, [&job](const auto& other) { return other.get() == &job; });
              // Last: it may destroy this.
              done(std::move(pictures));
            }
        );
      }

      ShellWaylandConnection& m_wayland;
      std::function<RenderContext*()> m_renderContext;
      FenceWatch& m_fences;
      bool& m_sharedMemory;
      bool m_pointer;
      // How the live request asked for its buffers.
      bool m_askedShared = false;
      Done m_done;
      std::unique_ptr<StillRequest> m_request;
      Scene m_scene;
      // What the overlay needs of the windows beyond the scene; in the order of m_scene.windows.
      std::vector<HeldView::Window> m_windows;
      std::vector<TextureHandle> m_textures;
      std::shared_ptr<std::vector<Mapping>> m_maps;
      std::vector<picture::Pixels> m_pixels;
      std::vector<std::shared_ptr<GpuJob>> m_jobs;
      std::vector<std::uint64_t> m_waits;
      std::shared_ptr<int> m_alive = std::make_shared<int>(0);
    };

  } // namespace

  class ScreencopyStill final : public HeldStill {
  public:
    ScreencopyStill(
        ShellWaylandConnection& wayland, std::function<RenderContext*()> renderContext, ScreencopyStill*& live,
        bool pointer, bool toggle, Done done
    )
        : m_wayland(wayland), m_renderContext(std::move(renderContext)), m_live(live), m_pointer(pointer),
          m_toggle(toggle), m_done(std::move(done)), m_capture(wayland), m_window(wayland) {
      for (const WaylandOutput& output : m_wayland.outputs()) {
        if (output.output != nullptr && output.logicalWidth > 0 && output.logicalHeight > 0) {
          m_screens->push_back({
              .output = output.output,
              .name = output.connectorName,
              .logical =
                  {.x = output.logicalX,
                   .y = output.logicalY,
                   .width = output.logicalWidth,
                   .height = output.logicalHeight},
              // The logical size is rounded: the image's width over it is not the scale.
              .scale = output.configuredScaleNumerator / 120.0,
              .image = {},
          });
        }
      }
      m_live = this;
      DeferredCall::callLaterIfAlive(m_alive, [this] { captureNext(); });
    }

    ~ScreencopyStill() override {
      if (m_live == this) {
        m_live = nullptr;
      }
      if (RenderContext* context = m_renderContext();
          !m_textures.empty() && context != nullptr && context->backend().makeCurrentNoSurface()) {
        for (TextureHandle& texture : m_textures) {
          context->backend().textureManager().unload(texture);
        }
      }
    }

    // The pictures as they will be saved, but for the pointer: the live one is over the overlay. Uploaded on the first
    // call, which comes once every screen has its picture.
    [[nodiscard]] HeldView view() const override {
      RenderContext* context = m_renderContext();
      if (m_textures.empty() && context != nullptr && context->backend().makeCurrentNoSurface()) {
        for (const Screen& screen : *m_screens) {
          const ScreencopyImage& image = screen.image.imageForCursor(false);
          m_textures.push_back(
              context->backend().textureManager().loadFromRgba(image.rgba.data(), image.width, image.height)
          );
        }
      }
      // A screen without a texture makes the overlay fail: it must not show the live screen instead.
      HeldView view;
      view.live = true;
      for (std::size_t i = 0; i < m_screens->size(); ++i) {
        const Screen& screen = (*m_screens)[i];
        const ScreencopyImage& image = screen.image.image;
        view.screens.push_back({
            .output = screen.name,
            .scale = screen.scale,
            .width = image.width,
            .height = image.height,
            .transform = 0,
            .texture = i < m_textures.size() ? m_textures[i].id : TextureId{},
        });
      }
      return view;
    }

    void outputsChanged() {
      const auto& outputs = m_wayland.outputs();
      const bool gone = std::ranges::any_of(*m_screens, [&](const Screen& screen) {
        return std::ranges::find(outputs, screen.output, &WaylandOutput::output) == outputs.end();
      });
      if (gone) {
        report(StillFailure{.screenRemoved = true});
      }
    }

    // Nothing is held: the overlay lies on the live screens.
    void addOverlay(wl_surface* /*surface*/) override {}

    void read(const capture_session::Target& target, bool pointer, bool toggle, ReadDone done) override {
      if (const auto* window = std::get_if<capture_session::WindowTarget>(&target)) {
        readWindow(window->identifier, std::move(done));
        return;
      }
      Scene scene;
      for (const Screen& screen : *m_screens) {
        const ScreencopyImage& image = screen.image.image;
        scene.screens.push_back({
            .name = screen.name,
            .logical = screen.logical,
            .scale = screen.scale,
            .source = scene.sources.size(),
        });
        scene.sources.push_back({.width = image.width, .height = image.height});
      }
      const auto plans = planPictures(scene, target);
      if (!plans) {
        failLater(m_alive, std::move(done), plans.error());
        return;
      }
      CursorToggleStatus status = CursorToggleStatus::Available;
      for (const Screen& screen : *m_screens) {
        if (!screen.image.canToggleCursor()) {
          status = screen.image.cursorStatus;
          break;
        }
      }
      Assembly parts = assembly(*plans, pointer, toggle, status, [this](const PlannedPicture& plan) {
        return std::ranges::any_of(plan.layout.layers, [this](const picture::Layer& layer) {
          return (*m_screens)[layer.source].image.alternative.has_value();
        });
      });
      auto renders = parts.renders;
      BlockingPool::instance().run<std::vector<ScreencopyImage>>(
          m_alive,
          [screens = m_screens, sources = scene.sources, renders = std::move(renders)] {
            std::vector<ScreencopyImage> images;
            for (const Render& render : renders) {
              std::vector<picture::Pixels> pixels;
              for (const Screen& screen : *screens) {
                const ScreencopyImage& image = screen.image.imageForCursor(render.pointer);
                pixels.push_back({
                    .data = image.rgba.data(),
                    .stride = static_cast<std::size_t>(image.width) * 4U,
                    .order = picture::PixelOrder::Rgba8,
                });
              }
              images.push_back(composed(render.layout, sources, pixels));
            }
            return images;
          },
          [parts = std::move(parts), done = std::move(done)](std::vector<ScreencopyImage> images) {
            done(assemble(parts, std::move(images)));
          }
      );
    }

  private:
    struct Screen {
      wl_output* output;
      std::string name;
      LogicalRect logical;
      double scale;
      ScreenshotImage image;
    };

    // Runs a copy of `done`, which may destroy this.
    void report(std::optional<StillFailure> failure) {
      const Done done = m_done;
      done(std::move(failure));
    }

    void captureNext() {
      if (m_next == m_screens->size()) {
        report(
            m_screens->empty() ? std::optional(StillFailure{.reason = "there is no screen to capture"}) : std::nullopt
        );
        return;
      }
      m_capture.capture(
          (*m_screens)[m_next].output, m_pointer, m_toggle,
          [this](std::optional<ScreenshotImage> image, std::string error) {
            if (!image) {
              // Later: ending the still destroys the capture that runs this.
              DeferredCall::callLaterIfAlive(m_alive, [this, error = std::move(error)] {
                report(StillFailure{.reason = error.empty() ? "the screen gave no picture" : error});
              });
              return;
            }
            (*m_screens)[m_next++].image = std::move(*image);
            DeferredCall::callLaterIfAlive(m_alive, [this] { captureNext(); });
          }
      );
    }

    void readWindow(const std::string& identifier, ReadDone done) {
      auto* handle = m_wayland.extHandleForIdentifier(identifier);
      if (handle == nullptr || !m_window.available()) {
        failLater(m_alive, std::move(done), "the window cannot be captured");
        return;
      }
      m_window.capture(
          handle, 0, 0, [this, done = std::move(done)](std::optional<ScreencopyImage> image, std::string error) {
            HeldStill::Pictures pictures = std::unexpected(error.empty() ? "the window gave no picture" : error);
            if (image) {
              // The capture does not say which screen drew the window; the highest scale never overstates its size.
              double scale = 1.0;
              for (const Screen& screen : *m_screens) {
                scale = std::max(scale, screen.scale);
              }
              pictures = std::vector{Picture{
                  .output = {},
                  .image = {
                      .image = std::move(*image),
                      .alternative = {},
                      .cursorVisible = false,
                      .cursorStatus = CursorToggleStatus::NotCaptured,
                      .scale = scale,
                  },
              }};
            }
            // Later: the read may end the still, which destroys the capture that runs this.
            DeferredCall::callLaterIfAlive(m_alive, [done, pictures = std::move(pictures)] { done(pictures); });
          }
      );
    }

    ShellWaylandConnection& m_wayland;
    std::function<RenderContext*()> m_renderContext;
    mutable std::vector<TextureHandle> m_textures;
    ScreencopyStill*& m_live;
    bool m_pointer;
    bool m_toggle;
    Done m_done;
    ScreenshotCapture m_capture;
    ToplevelThumbnailCapture m_window;
    // Shared with the worker that composes the pictures.
    std::shared_ptr<std::vector<Screen>> m_screens = std::make_shared<std::vector<Screen>>();
    std::size_t m_next = 0;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

  FenceWatch::~FenceWatch() {
    for (const auto& [id, wait] : m_waits) {
      if (wait.fd >= 0) {
        ::close(wait.fd);
      }
    }
  }

  std::uint64_t FenceWatch::wait(int fd, std::function<void()> ready) {
    m_waits.emplace(++m_last, Wait{.fd = fd, .ready = std::move(ready)});
    return m_last;
  }

  void FenceWatch::cancel(std::uint64_t wait) {
    const auto it = m_waits.find(wait);
    if (it == m_waits.end()) {
      return;
    }
    if (it->second.fd >= 0) {
      ::close(it->second.fd);
    }
    m_waits.erase(it);
  }

  int FenceWatch::pollTimeoutMs() const {
    return std::ranges::any_of(m_waits, [](const auto& entry) { return entry.second.fd < 0; }) ? 0 : -1;
  }

  void FenceWatch::doAddPollFds(std::vector<pollfd>& fds) {
    m_polled.clear();
    for (const auto& [id, wait] : m_waits) {
      if (wait.fd >= 0) {
        fds.push_back({.fd = wait.fd, .events = POLLIN, .revents = 0});
        m_polled.push_back(id);
      }
    }
  }

  void FenceWatch::dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) {
    std::vector<std::uint64_t> ready;
    for (std::size_t i = 0; i < m_polled.size() && startIdx + i < fds.size(); ++i) {
      if (fds[startIdx + i].revents != 0) {
        ready.push_back(m_polled[i]);
      }
    }
    for (const auto& [id, wait] : m_waits) {
      if (wait.fd < 0) {
        ready.push_back(id);
      }
    }
    for (const std::uint64_t id : ready) {
      // An earlier one may have cancelled it.
      const auto it = m_waits.find(id);
      if (it == m_waits.end()) {
        continue;
      }
      const std::function<void()> run = std::move(it->second.ready);
      cancel(id);
      run();
    }
  }

  ScreenStillPort::ScreenStillPort(ShellWaylandConnection& wayland, std::function<RenderContext*()> renderContext)
      : m_wayland(wayland), m_renderContext(std::move(renderContext)) {}

  ScreenStillPort::~ScreenStillPort() = default;

  std::unique_ptr<HeldStill> ScreenStillPort::take(bool pointer, bool toggle, Done done) {
    auto still = std::make_unique<CompositorStill>(
        m_wayland, m_renderContext, m_fences, m_sharedMemory, pointer || toggle, done
    );
    if (still->ask()) {
      // The compositor copies while the reader is built.
      wl_display_flush(m_wayland.display());
      prepareRead();
      return still;
    }
    return std::make_unique<ScreencopyStill>(
        m_wayland, m_renderContext, m_screencopy, pointer, toggle, std::move(done)
    );
  }

  void ScreenStillPort::prepareRead() {
    RenderContext* context = m_renderContext();
    if (context != nullptr && context->backend().makeCurrentNoSurface()) {
      context->backend().preparePictureRead();
    }
  }

  void ScreenStillPort::outputsChanged() {
    if (m_screencopy != nullptr) {
      m_screencopy->outputsChanged();
    }
  }

} // namespace capture
