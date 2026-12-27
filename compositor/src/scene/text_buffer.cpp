#include "scene/text_buffer.h"

#include "core/log.h"
#include "wlr.h"

extern "C" {
#include <wlr/interfaces/wlr_buffer.h>
}

#include <algorithm>
#include <cairo.h>
#include <chrono>
#include <format>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <drm_fourcc.h>
#include <glib.h>
#include <pango/pangocairo.h>
#include <thread>
#include <pthread.h>
#include <mutex>
#include <future>
#include <functional>
#include <deque>
#include <condition_variable>

namespace {

  struct CairoBuffer {
    wlr_buffer base;
    cairo_surface_t* surface = nullptr;
  };

  void cairoBufferDestroy(wlr_buffer* wlrBuf) {
    CairoBuffer* buf;
    buf = wl_container_of(wlrBuf, buf, base);
    cairo_surface_destroy(buf->surface);
    delete buf;
  }

  bool
  cairoBufferBeginDataPtrAccess(wlr_buffer* wlrBuf, uint32_t /*flags*/, void** data, uint32_t* format, size_t* stride) {
    CairoBuffer* buf;
    buf = wl_container_of(wlrBuf, buf, base);
    *data = cairo_image_surface_get_data(buf->surface);
    *format = DRM_FORMAT_ARGB8888;
    *stride = static_cast<size_t>(cairo_image_surface_get_stride(buf->surface));
    return true;
  }

  void cairoBufferEndDataPtrAccess(wlr_buffer* /*wlrBuf*/) {}

  const wlr_buffer_impl kCairoBufferImpl = {
      .destroy = cairoBufferDestroy,
      .get_dmabuf = nullptr,
      .get_shm = nullptr,
      .begin_data_ptr_access = cairoBufferBeginDataPtrAccess,
      .end_data_ptr_access = cairoBufferEndDataPtrAccess,
  };

  CairoBuffer* createCairoBuffer(int width, int height) {
    auto* buf = new CairoBuffer;
    buf->surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    wlr_buffer_init(&buf->base, &kCairoBufferImpl, width, height);
    return buf;
  }

  // Subpixel antialiasing assumes an opaque, pixel-aligned destination; these textures are blended, so it fringes.
  void useGrayscaleAntialias(cairo_t* cr) {
    cairo_font_options_t* options = cairo_font_options_create();
    cairo_get_font_options(cr, options);
    cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_GRAY);
    cairo_set_font_options(cr, options);
    cairo_font_options_destroy(options);
  }

} // namespace

namespace andromeda {

  std::string escapeMarkup(std::string_view text) {
    gchar* escaped = g_markup_escape_text(text.data(), static_cast<gssize>(text.size()));
    std::string result(escaped);
    g_free(escaped);
    return result;
  }

  wlr_buffer* imageBuffer(cairo_surface_t* surface) {
    auto* buf = new CairoBuffer;
    buf->surface = cairo_surface_reference(surface);
    wlr_buffer_init(
        &buf->base, &kCairoBufferImpl, cairo_image_surface_get_width(surface), cairo_image_surface_get_height(surface)
    );
    return &buf->base;
  }

  void ShownImage::show(wlr_scene_buffer* node, wlr_buffer* image) {
    if (node->buffer != image) {
      wlr_scene_buffer_set_buffer(node, image);
    }
    if (m_image != image) {
      reset();
      m_image = wlr_buffer_lock(image);
    }
  }

  void ShownImage::reset() {
    if (m_image != nullptr) {
      wlr_buffer_unlock(m_image);
      m_image = nullptr;
    }
  }

  // An output's scale is a float, so a whole number of pixels can land a hair above itself.
  static constexpr double kPixelNoise = 1e-3;

  int rasterPixels(double logical, double scale) {
    return std::max(1, static_cast<int>(std::ceil(logical * scale - kPixelNoise)));
  }

  double rasterScale(const wlr_output* output) {
    return output != nullptr && output->scale > 0.0F ? static_cast<double>(output->scale) : 1.0;
  }

  std::string tokenFont(const Tokens::Type& type, double ui) {
    return std::format("{} {}px", Tokens::fontFamily, type.size * ui);
  }

  wlr_scene_buffer* addTextNode(wlr_scene_tree* parent, const TextBufferResult& rendered) {
    if (rendered.buffer == nullptr) {
      return nullptr;
    }
    wlr_scene_buffer* node = wlr_scene_buffer_create(parent, rendered.buffer);
    wlr_buffer_drop(rendered.buffer);
    if (node != nullptr) {
      wlr_scene_buffer_set_dest_size(node, rendered.logicalWidth, rendered.logicalHeight);
      node->point_accepts_input = [](wlr_scene_buffer*, double*, double*) { return false; };
    }
    return node;
  }

  static TextBufferResult renderTextBufferHere(const TextBufferParams& params) {
    const double scale = params.scale > 0.0 ? params.scale : 1.0;
    const auto device = [scale](int logical) { return static_cast<int>(std::lround(logical * scale)); };

    // The layout is shaped in device pixels, so glyph advances round on the output's own grid.
    PangoFontDescription* fontDesc = pango_font_description_from_string(params.font.c_str());
    const double fontScale = scale * params.fontScale;
    if (pango_font_description_get_size_is_absolute(fontDesc)) {
      pango_font_description_set_absolute_size(fontDesc, pango_font_description_get_size(fontDesc) * fontScale);
    }
    const auto makeLayout = [&](cairo_t* cr, int width) {
      useGrayscaleAntialias(cr);
      PangoLayout* layout = pango_cairo_create_layout(cr);
      // Point sizes, the description's and the markup's, scale through the resolution.
      PangoContext* context = pango_layout_get_context(layout);
      const double dpi =
          pango_cairo_font_map_get_resolution(PANGO_CAIRO_FONT_MAP(pango_context_get_font_map(context)));
      pango_cairo_context_set_resolution(context, dpi * fontScale);
      pango_layout_context_changed(layout);
      pango_layout_set_font_description(layout, fontDesc);
      pango_layout_set_width(layout, width * PANGO_SCALE);
      if (params.ellipsize) {
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        pango_layout_set_single_paragraph_mode(layout, TRUE);
      } else {
        pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
        pango_layout_set_indent(layout, -device(params.hangingIndent) * PANGO_SCALE);
      }
      pango_layout_set_markup(layout, params.markup.c_str(), -1);
      return layout;
    };

    // Measure with a throwaway 1×1 surface.
    const int maxWidth = std::max(1, device(params.maxWidth));
    cairo_surface_t* measureSurface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t* measureCr = cairo_create(measureSurface);
    PangoLayout* measureLayout = makeLayout(measureCr, maxWidth);
    int textW = 0;
    int textH = 0;
    pango_layout_get_pixel_size(measureLayout, &textW, &textH);
    g_object_unref(measureLayout);
    cairo_destroy(measureCr);
    cairo_surface_destroy(measureSurface);

    // The logical size holds every device pixel of the text, so the pixel the scene may cut is empty.
    const auto logical = [scale](int pixels) { return static_cast<int>(std::ceil(pixels / scale - kPixelNoise)); };
    const int logicalW = logical(textW) + params.padding * 2;
    const int logicalH = logical(textH) + params.padding * 2;
    CairoBuffer* cairoBuf = createCairoBuffer(rasterPixels(logicalW, scale), rasterPixels(logicalH, scale));
    cairo_t* cr = cairo_create(cairoBuf->surface);

    // Background.
    cairo_set_source_rgba(cr, params.bgR, params.bgG, params.bgB, params.bgA);
    cairo_paint(cr);

    // An ellipsized line keeps the measuring width: shaping it to its own measured width can round into a second cut.
    PangoLayout* layout = makeLayout(cr, params.ellipsize ? maxWidth : textW);
    // A right-to-left line sits at the far side of the layout's width, outside a buffer as wide as the text.
    PangoRectangle placed;
    pango_layout_get_pixel_extents(layout, nullptr, &placed);
    cairo_move_to(cr, device(params.padding) - placed.x, device(params.padding));
    pango_cairo_show_layout(cr, layout);

    g_object_unref(layout);
    pango_font_description_free(fontDesc);
    cairo_destroy(cr);
    cairo_surface_flush(cairoBuf->surface);

    return {
        .buffer = &cairoBuf->base,
        .logicalWidth = logicalW,
        .logicalHeight = logicalH,
    };
  }

  namespace {
    // Pango keeps a font map per thread and builds each font set (size, weight, scale) on first use; on the main
    // thread that first use stalled the first overview open by 25-55 ms. All text renders on this one thread, which
    // warms its font map at startup, so the main thread only waits for the render itself.
    class TextThread {
    public:
      static TextThread& instance() {
        static TextThread thread;
        return thread;
      }

      void post(std::function<void()> job) {
        {
          const std::lock_guard lock(m_mutex);
          m_jobs.push_back(std::move(job));
        }
        m_wake.notify_one();
      }

      // Runs job only when no posted job waits, so a render waits at most for the idle job already running.
      void postIdle(std::function<void()> job) {
        {
          const std::lock_guard lock(m_mutex);
          m_idleJobs.push_back(std::move(job));
        }
        m_wake.notify_one();
      }

      TextBufferResult render(const TextBufferParams& params) {
        // At exit the thread stops before the last windows go, and a window on its way out can still redraw its title
        // bar. A job posted then would never run, so the compositor would wait for it forever.
        if (std::this_thread::get_id() == m_thread.get_id() || !m_thread.joinable()) {
          return renderTextBufferHere(params);
        }
        std::packaged_task<TextBufferResult()> task([&params] { return renderTextBufferHere(params); });
        std::future<TextBufferResult> result = task.get_future();
        post([&task] { task(); });
        return result.get();
      }

      void stop() {
        {
          const std::lock_guard lock(m_mutex);
          m_stop = true;
        }
        m_wake.notify_one();
        if (m_thread.joinable()) {
          m_thread.join();
        }
      }

    private:
      TextThread() : m_thread([this] { loop(); }) {}
      ~TextThread() { stop(); }

      void loop() {
        pthread_setname_np(pthread_self(), "andromeda-text");
        for (;;) {
          std::function<void()> job;
          {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [this] { return m_stop || !m_jobs.empty() || !m_idleJobs.empty(); });
            if (m_stop && m_jobs.empty()) {
              return;
            }
            auto& queue = m_jobs.empty() ? m_idleJobs : m_jobs;
            job = std::move(queue.front());
            queue.pop_front();
          }
          job();
        }
      }

      std::mutex m_mutex;
      std::condition_variable m_wake;
      std::deque<std::function<void()>> m_jobs;
      std::deque<std::function<void()>> m_idleJobs;
      bool m_stop = false;
      std::thread m_thread;
    };
  } // namespace

  TextBufferResult renderTextBuffer(const TextBufferParams& params) { return TextThread::instance().render(params); }

  void stopTextRendering() { TextThread::instance().stop(); }

  void warmTextRendering(std::vector<double> scales) {
    // Warms the text thread's font sets with the overview chrome's sizes and weights (overview/chrome.cpp), one idle job
    // per font set. Every glyph of the chrome is in the UI font, so no fallback font loads.
    std::ranges::sort(scales);
    scales.erase(std::ranges::unique(scales).begin(), scales.end());
    std::string markup;
    for (const char* weight : {"normal", "500", "600", "bold"}) {
      markup += std::string("<span weight='") + weight + "'>Desktop 1 · ▼ ✓ +</span>";
    }
    const auto start = std::chrono::steady_clock::now();
    const Tokens::Type* const types[] = {
        &Tokens::typeCaption, &Tokens::typeFootnote, &Tokens::typeBody, &Tokens::typeLarge
    };
    for (const double scale : scales) {
      for (const Tokens::Type* type : types) {
        const bool last = scale == scales.back() && type == types[std::size(types) - 1];
        TextThread::instance().postIdle([markup, scale, last, start, font = tokenFont(*type)] {
          if (wlr_buffer* buffer = renderTextBufferHere({.markup = markup, .font = font, .scale = scale}).buffer) {
            wlr_buffer_drop(buffer);
          }
          if (last) {
            constexpr Logger kLog("text");
            kLog.debug(
                "text rendering warmed {:.1f} ms after the request",
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()
            );
          }
        });
      }
    }
  }

} // namespace andromeda
