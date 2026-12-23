#include "scene/text_buffer.h"

#include "core/log.h"
#include "design_tokens.h"
#include "wlr.h"

extern "C" {
#include <wlr/interfaces/wlr_buffer.h>
}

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

  static TextBufferResult renderTextBufferHere(const TextBufferParams& params) {
    const double scale = std::max(1.0, params.scale);

    // Measure text with a throwaway 1×1 surface, scaled for HiDPI.
    cairo_surface_t* measureSurface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t* measureCr = cairo_create(measureSurface);
    cairo_scale(measureCr, scale, scale);
    useGrayscaleAntialias(measureCr);
    PangoLayout* measureLayout = pango_cairo_create_layout(measureCr);
    PangoFontDescription* fontDesc = pango_font_description_from_string(params.font.c_str());
    pango_layout_set_font_description(measureLayout, fontDesc);
    const auto shapeLayout = [&params](PangoLayout* layout, int width) {
      pango_layout_set_width(layout, width * PANGO_SCALE);
      if (params.ellipsize) {
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        pango_layout_set_single_paragraph_mode(layout, TRUE);
      } else {
        pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
        pango_layout_set_indent(layout, -params.hangingIndent * PANGO_SCALE);
      }
    };
    shapeLayout(measureLayout, params.maxWidth);
    pango_layout_set_markup(measureLayout, params.markup.c_str(), -1);

    // pango_layout_get_pixel_size returns logical (pre-transform) dimensions.
    int textW = 0;
    int textH = 0;
    pango_layout_get_pixel_size(measureLayout, &textW, &textH);
    g_object_unref(measureLayout);
    cairo_destroy(measureCr);
    cairo_surface_destroy(measureSurface);

    // Compute logical and device-pixel dimensions.
    const int logicalW = textW + params.padding * 2;
    const int logicalH = textH + params.padding * 2;
    int pixelW = static_cast<int>(std::ceil(logicalW * scale));
    int pixelH = static_cast<int>(std::ceil(logicalH * scale));
    pixelW = std::max(pixelW, 1);
    pixelH = std::max(pixelH, 1);

    // Render to a CairoBuffer at device-pixel resolution.
    CairoBuffer* cairoBuf = createCairoBuffer(pixelW, pixelH);
    cairo_t* cr = cairo_create(cairoBuf->surface);
    cairo_scale(cr, scale, scale);
    useGrayscaleAntialias(cr);

    // Background.
    cairo_set_source_rgba(cr, params.bgR, params.bgG, params.bgB, params.bgA);
    cairo_paint(cr);

    // Text (all coordinates are logical; cairo_scale handles device mapping).
    PangoLayout* layout = pango_cairo_create_layout(cr);
    pango_layout_set_font_description(layout, fontDesc);
    // An ellipsized line keeps the measuring width: shaping it to its own measured width can round into a second cut.
    shapeLayout(layout, params.ellipsize ? params.maxWidth : textW);
    pango_layout_set_markup(layout, params.markup.c_str(), -1);
    cairo_move_to(cr, params.padding, params.padding);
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
        if (std::this_thread::get_id() == m_thread.get_id()) {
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

  void warmTextRendering() {
    // Warms the text thread's font sets with the overview chrome's sizes and weights (overview/chrome.cpp), at the two
    // device scales outputs round to (ceil of the output scale), one idle job per font set. The symbols (·, ▾, ▏) load
    // the fallback font.
    std::string markup;
    for (const char* weight : {"normal", "500", "600", "bold"}) {
      markup += std::string("<span weight='") + weight + "'>Desktop 1 · ▾ ▏ +</span>";
    }
    const auto start = std::chrono::steady_clock::now();
    const Tokens::Type* const types[] = {
        &Tokens::typeCaption, &Tokens::typeFootnote, &Tokens::typeBody, &Tokens::typeLarge
    };
    for (const double scale : {1.0, 2.0}) {
      for (const Tokens::Type* type : types) {
        const bool last = scale == 2.0 && type == types[std::size(types) - 1];
        // The chrome's font strings (overview/chrome.cpp tokenFont): another family would leave its fonts cold.
        TextThread::instance().postIdle([markup, scale, last, start,
                                         font = std::format("{} {}px", Tokens::fontFamily, type->size)] {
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
