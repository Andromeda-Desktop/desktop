#include "painter.h"

#include "core/deferred_call.h"
#include "look.h"
#include "markup/annotation_raster.h"

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <utility>

namespace markup_app {
  namespace {

    struct SurfaceEnd {
      void operator()(cairo_surface_t* surface) const { cairo_surface_destroy(surface); }
    };
    using Surface = std::unique_ptr<cairo_surface_t, SurfaceEnd>;

    [[nodiscard]] int pixels(double length) { return std::max(1, static_cast<int>(std::lround(length))); }

    [[nodiscard]] Surface resized(cairo_surface_t* source, int width, int height, cairo_filter_t filter) {
      Surface small(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height));
      cairo_t* cr = cairo_create(small.get());
      cairo_scale(
          cr, static_cast<double>(width) / cairo_image_surface_get_width(source),
          static_cast<double>(height) / cairo_image_surface_get_height(source)
      );
      cairo_set_source_surface(cr, source, 0.0, 0.0);
      cairo_pattern_set_filter(cairo_get_source(cr), filter);
      cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
      cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
      cairo_paint(cr);
      cairo_destroy(cr);
      return small;
    }

    // The picture, and each time half of it: a slider that changes the scale then never reads all of a large picture.
    class Sizes {
    public:
      explicit Sizes(const markup::Picture& picture) : m_width(picture.width), m_height(picture.height) {
        m_halves.emplace_back(markup::toCairo(picture));
      }

      // The picture `scale` times as large, for the screen.
      [[nodiscard]] Surface at(double scale) {
        if (m_halves.front() == nullptr) {
          return nullptr;
        }
        scale = std::min(scale, 1.0);
        std::size_t level = 0;
        for (double half = 0.5; half >= scale; half /= 2.0) {
          if (++level == m_halves.size()) {
            cairo_surface_t* last = m_halves.back().get();
            const int width = cairo_image_surface_get_width(last) / 2;
            const int height = cairo_image_surface_get_height(last) / 2;
            if (width == 0 || height == 0) {
              --level;
              break;
            }
            m_halves.push_back(resized(last, width, height, CAIRO_FILTER_BILINEAR));
          }
        }
        return resized(m_halves[level].get(), pixels(m_width * scale), pixels(m_height * scale), CAIRO_FILTER_BEST);
      }

    private:
      int m_width;
      int m_height;
      std::vector<Surface> m_halves;
    };

    // The part of the picture with its marks, from the picture at this scale.
    [[nodiscard]] markup::Picture drawPart(cairo_surface_t* picture, const Painter::View& view) {
      if (picture == nullptr) {
        return {};
      }
      const int width = cairo_image_surface_get_width(picture);
      const int height = cairo_image_surface_get_height(picture);
      const double scale = view.scale * view.unit;
      const int x = std::clamp(static_cast<int>(std::lround(view.part.x * scale)), 0, width - 1);
      const int y = std::clamp(static_cast<int>(std::lround(view.part.y * scale)), 0, height - 1);
      const Surface canvas(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height));
      cairo_t* cr = cairo_create(canvas.get());
      cairo_set_source_surface(cr, picture, 0.0, 0.0);
      cairo_paint(cr);
      cairo_scale(cr, scale, scale);
      markup::renderAnnotations(cr, view.marks, picture, scale, view.part);
      cairo_destroy(cr);
      markup::Picture out{
          .width = std::min(pixels(view.part.width * scale), width - x),
          .height = std::min(pixels(view.part.height * scale), height - y),
      };
      markup::copyArgb32RectToRgba(canvas.get(), x, y, out.width, out.height, out.rgba);
      return out;
    }

  } // namespace

  // What the thread keeps from one view to the next.
  struct Painter::Canvas {
    std::shared_ptr<const markup::Picture> picture;
    std::optional<Sizes> sizes;
    double scale = 0.0;
    Surface shrunk;

    markup::AnnotationFrame frame;
    int width = 0;
    int height = 0;
    std::shared_ptr<const markup::Picture> framed;
  };

  Painter::Painter() : m_canvas(std::make_shared<Canvas>()), m_thread([this] { loop(); }) {}

  Painter::~Painter() {
    {
      const std::scoped_lock lock(m_mutex);
      m_stop = true;
    }
    m_wake.notify_one();
    m_thread.join();
  }

  void Painter::loop() {
    for (;;) {
      std::function<std::function<void()>()> work;
      {
        std::unique_lock lock(m_mutex);
        m_wake.wait(lock, [this] { return m_stop || !m_queue.empty() || m_view; });
        if (m_stop) {
          return;
        }
        if (!m_queue.empty()) {
          work = std::move(m_queue.front());
          m_queue.pop_front();
        } else {
          work = std::exchange(m_view, {});
        }
      }
      if (auto then = work()) {
        DeferredCall::callLaterIfAlive(m_alive, std::move(then));
      }
    }
  }

  void Painter::run(std::function<std::function<void()>()> work) {
    {
      const std::scoped_lock lock(m_mutex);
      m_queue.push_back(std::move(work));
    }
    m_wake.notify_one();
  }

  void Painter::show(View view, std::function<void(Painted)> done) {
    {
      const std::scoped_lock lock(m_mutex);
      m_view = [canvas = m_canvas, view = std::move(view), done = std::move(done)]() -> std::function<void()> {
        if (canvas->picture != view.picture) {
          canvas->sizes.emplace(*view.picture);
          canvas->picture = view.picture;
          canvas->scale = 0.0;
        }
        if (canvas->scale != view.scale) {
          canvas->shrunk = canvas->sizes->at(view.scale);
          canvas->scale = view.scale;
        }
        auto painted = std::make_shared<Painted>();
        painted->picture = drawPart(canvas->shrunk.get(), view);
        const markup::AnnotationFrame frame = scaled(view.frame, view.scale);
        const markup::Picture& part = painted->picture;
        painted->layout = markup::layoutFrame(part.width, part.height, frame);
        const bool bare = std::holds_alternative<markup::NoBackground>(frame.background) && !frame.shadow.has_value();
        if (bare) {
          canvas->framed.reset();
          canvas->width = 0;
        } else if (canvas->frame != frame || canvas->width != part.width || canvas->height != part.height) {
          // The picture's own place stays empty: it lies over the frame as a picture of its own.
          markup::Picture hole{.width = part.width, .height = part.height, .rgba = {}};
          hole.rgba.resize(part.rgba.size());
          canvas->framed = std::make_shared<const markup::Picture>(markup::applyFrame(hole, frame));
          canvas->frame = frame;
          canvas->width = part.width;
          canvas->height = part.height;
        }
        painted->frame = canvas->framed;
        return [painted, done] { done(std::move(*painted)); };
      };
    }
    m_wake.notify_one();
  }

  void Painter::finish(
      std::shared_ptr<const markup::Picture> picture, markup::AnnotationDocument document, double unit,
      markup::AnnotationFrame frame, std::function<void(markup::Picture)> done
  ) {
    run([picture = std::move(picture), document = std::move(document), unit, frame, done = std::move(done)] {
      auto finished = std::make_shared<markup::Picture>(
          markup::composeExport(*picture, picture->width / unit, picture->height / unit, document)
      );
      if (!finished->rgba.empty() && frame != markup::AnnotationFrame{}) {
        *finished = markup::applyFrame(*finished, frame);
      }
      return [finished, done] { done(std::move(*finished)); };
    });
  }

  markup::Picture paintPart(const Painter::View& view) {
    const Surface shrunk = Sizes(*view.picture).at(view.scale);
    return drawPart(shrunk.get(), view);
  }

} // namespace markup_app
