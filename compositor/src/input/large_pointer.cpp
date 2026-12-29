#include "input/large_pointer.h"

#include "core/animation_loop.h"
#include "core/event_time.h"
#include "core/render_device.h"
#include "design_tokens.h"
#include "output/output.h"
#include "output/screens.h"
#include "policy/policy_context.h"
#include "scene/scene_layers.h"
#include "scene/text_buffer.h"
#include "scene/update_batch.h"
#include "settings/animation_settings.h"
#include "settings/appearance_settings.h"
#include "util/main_loop_worker.h"
#include "wlr.h"

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <cstring>
#include <utility>

namespace andromeda {

  namespace {

    // Large enough to find across a room, small enough to still point with. A cursor that is large already grows less.
    constexpr double kGrowth = 4.0;
    constexpr double kLeastGrowth = 1.5;
    constexpr double kLargeSize = 160.0; // layout pixels
    // How long it stays after the last motion that was a shake.
    constexpr uint32_t kHoldMsec = 300;
    // No theme has cursors this large; a broken file may say so.
    constexpr uint32_t kMaxPixels = 1024;

    // An arrow read from a theme, on its way from the worker thread to the scene.
    struct Pixels {
      std::shared_ptr<cairo_surface_t> surface;
      double tipX = 0.0;
      double tipY = 0.0;
    };

    Pixels copyPixels(const wlr_xcursor_image& image) {
      if (image.buffer == nullptr
          || image.width == 0
          || image.height == 0
          || image.width > kMaxPixels
          || image.height > kMaxPixels) {
        return {};
      }
      const auto width = static_cast<int>(image.width);
      const auto height = static_cast<int>(image.height);
      // Xcursor pixels are premultiplied ARGB, as Cairo's are.
      std::shared_ptr<cairo_surface_t> surface(
          cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height), cairo_surface_destroy
      );
      if (cairo_surface_status(surface.get()) != CAIRO_STATUS_SUCCESS) {
        return {};
      }
      cairo_surface_flush(surface.get());
      unsigned char* rows = cairo_image_surface_get_data(surface.get());
      const int stride = cairo_image_surface_get_stride(surface.get());
      const std::size_t rowBytes = static_cast<std::size_t>(width) * 4;
      for (int y = 0; y < height; ++y) {
        std::memcpy(rows + (static_cast<std::ptrdiff_t>(y) * stride), image.buffer + (y * rowBytes), rowBytes);
      }
      cairo_surface_mark_dirty(surface.get());
      return {
          .surface = std::move(surface),
          .tipX = static_cast<double>(image.hotspot_x),
          .tipY = static_cast<double>(image.hotspot_y),
      };
    }

    // Loads the whole theme at that size for its one arrow, so only a worker may call it.
    Pixels readArrow(const std::string& theme, int pixels) {
      wlr_xcursor_theme* loaded = wlr_xcursor_theme_load(theme.empty() ? nullptr : theme.c_str(), pixels);
      if (loaded == nullptr) {
        return {};
      }
      Pixels arrow;
      const wlr_xcursor* cursor = wlr_xcursor_theme_get_cursor(loaded, "default");
      if (cursor == nullptr) {
        cursor = wlr_xcursor_theme_get_cursor(loaded, "left_ptr");
      }
      if (cursor != nullptr && cursor->image_count > 0) {
        arrow = copyPixels(*cursor->images[0]);
      }
      wlr_xcursor_theme_destroy(loaded);
      return arrow;
    }

    double largeSize(int size) { return std::max(size * kLeastGrowth, std::min(size * kGrowth, kLargeSize)); }

  } // namespace

  struct LargePointer::Picture {
    explicit Picture(const Pixels& pixels)
        : buffer(imageBuffer(pixels.surface.get())), width(cairo_image_surface_get_width(pixels.surface.get())),
          height(cairo_image_surface_get_height(pixels.surface.get())), tipX(pixels.tipX), tipY(pixels.tipY) {}
    ~Picture() { wlr_buffer_drop(buffer); }
    Picture(const Picture&) = delete;
    Picture& operator=(const Picture&) = delete;

    wlr_buffer* buffer;
    double width;
    double height;
    double tipX;
    double tipY;
  };

  LargePointer::LargePointer(const PolicyContext& context, std::function<void()> gone)
      : m_context(context), m_gone(std::move(gone)) {
    m_context.model.animation.add(*this);
  }

  LargePointer::~LargePointer() {
    drop();
    if (m_holdTimer != nullptr) {
      wl_event_source_remove(m_holdTimer);
    }
    m_context.model.animation.remove(*this);
  }

  void LargePointer::prepare(const std::string& theme, int size) {
    // One image serves every output: the sharpest one needs the most pixels, and the others draw it smaller.
    double scale = 1.0;
    for (const auto& output : m_context.model.screens.all()) {
      scale = std::max(scale, static_cast<double>(output->wlr()->scale));
    }
    const Source source{.theme = theme, .size = size, .scale = scale};
    if (source == m_largeSource || source == m_reading) {
      return;
    }
    if (m_worker == nullptr) {
      m_worker = std::make_unique<MainLoopWorker>(
          wl_display_get_event_loop(m_context.model.device.display()), "andro-pointer"
      );
    }
    m_reading = source;
    m_worker->post<Pixels>(
        [source] {
          return readArrow(source.theme, static_cast<int>(std::ceil(largeSize(source.size) * source.scale)));
        },
        [this, source](const Pixels& arrow) {
          if (source != m_reading) {
            return; // the theme or the scale changed again meanwhile
          }
          m_reading = {};
          m_largeSource = source;
          m_large = arrow.surface != nullptr ? std::make_unique<Picture>(arrow) : nullptr;
          m_drawn = nullptr;
          if (shown()) {
            fitLargeWidth();
            place();
          }
        }
    );
  }

  // The theme's own large arrow is drawn pixel for pixel when it is about that size.
  void LargePointer::fitLargeWidth() {
    m_largeWidth = m_width * largeSize(m_size) / m_size;
    if (m_large != nullptr) {
      const double own = m_large->width / m_largeSource.scale;
      if (std::abs(own - m_largeWidth) < m_largeWidth * 0.1) {
        m_largeWidth = own;
      }
    }
  }

  void LargePointer::show(const wlr_xcursor_image& arrow, int size, double scale) {
    if (shown()) {
      return;
    }
    const Pixels pixels = copyPixels(arrow);
    if (pixels.surface == nullptr) {
      return;
    }
    // The root's newest child is drawn last, over the lock screen too.
    m_node = wlr_scene_buffer_create(&m_context.model.layers.scene()->tree, nullptr);
    if (m_node == nullptr) {
      return;
    }
    m_node->point_accepts_input = [](wlr_scene_buffer*, double*, double*) { return false; };
    // The scene goes before the cursor when the session ends.
    m_nodeDestroy.connect(&m_node->node.events.destroy, [this](void*) {
      m_nodeDestroy.disconnect();
      m_node = nullptr;
    });
    m_arrow = std::make_unique<Picture>(pixels);
    m_width = m_arrow->width / scale;
    m_size = size;
    fitLargeWidth();
    m_growth.snap(0.0);
    place();
    stay();
  }

  void LargePointer::stay() {
    m_shakenMsec = monotonicMsec();
    if (!m_holdArmed) {
      if (m_holdTimer == nullptr) {
        m_holdTimer =
            wl_event_loop_add_timer(wl_display_get_event_loop(m_context.model.device.display()), onHoldTimer, this);
      }
      wl_event_source_timer_update(m_holdTimer, kHoldMsec);
      m_holdArmed = true;
    }
    growTo(1.0);
  }

  // Motion only stamps the time; the timer runs on for the rest when it fires early.
  int LargePointer::onHoldTimer(void* data) {
    auto* self = static_cast<LargePointer*>(data);
    const uint32_t still = monotonicMsec() - self->m_shakenMsec;
    if (still < kHoldMsec) {
      wl_event_source_timer_update(self->m_holdTimer, static_cast<int>(kHoldMsec - still));
      return 0;
    }
    self->m_holdArmed = false;
    self->growTo(0.0);
    return 0;
  }

  void LargePointer::growTo(double target) {
    if (!shown() || (m_growth.target() == target && (m_growth.animating() || m_growth.current() == target))) {
      return;
    }
    if (!animationSettings().enabled || appearanceSettings().reduceMotion) {
      m_growth.snap(target);
      if (target > 0.0) {
        place();
      } else {
        leave();
      }
      return;
    }
    m_growth.steerSpring(target, motionSpring(target > 0.0 ? Tokens::springOpen : Tokens::springClose));
    for (const auto& output : m_context.model.screens.all()) {
      output->requestFrame();
    }
  }

  bool LargePointer::tickAnimations(double nowMsec) {
    if (!m_growth.tick(nowMsec)) {
      return false;
    }
    static_cast<void>(m_growth.finishSpringTail(m_largeWidth));
    if (m_growth.animating() || m_growth.target() > 0.0) {
      place();
    } else {
      leave();
    }
    return m_growth.animating();
  }

  void LargePointer::leave() {
    drop();
    m_gone();
  }

  void LargePointer::drop() {
    if (!shown()) {
      return;
    }
    wlr_scene_node_destroy(&m_node->node);
    m_node = nullptr;
    m_drawn = nullptr;
    m_arrow.reset();
    m_growth.snap(0.0);
    if (m_holdArmed) {
      wl_event_source_timer_update(m_holdTimer, 0);
      m_holdArmed = false;
    }
  }

  void LargePointer::moveTo(double x, double y) {
    m_x = x;
    m_y = y;
    if (shown()) {
      place();
    }
  }

  double LargePointer::magnification() const {
    return shown() ? std::lerp(1.0, m_largeWidth / m_width, m_growth.current()) : 1.0;
  }

  void LargePointer::place() {
    const Picture& picture = m_large != nullptr ? *m_large : *m_arrow;
    const Output* output = m_context.model.screens.at(m_x, m_y);
    const double pixels = output != nullptr ? output->wlr()->scale : 1.0;
    const wlr_box screen = output != nullptr ? output->layoutBox() : wlr_box{};

    const double width = m_width * magnification();
    const double ratio = width / picture.width;
    const auto aligned = [pixels](double at, double origin) {
      return origin + (std::round((at - origin) * pixels) / pixels);
    };
    const double x = aligned(m_x - (picture.tipX * ratio), screen.x);
    const double y = aligned(m_y - (picture.tipY * ratio), screen.y);
    const double height = picture.height * ratio;

    const int left = static_cast<int>(std::floor(x));
    const int top = static_cast<int>(std::floor(y));
    const SceneUpdateBatch batch(m_context.model.layers.scene());
    if (m_drawn != &picture) {
      wlr_scene_buffer_set_buffer(m_node, picture.buffer);
      m_drawn = &picture;
    }
    wlr_scene_node_set_position(&m_node->node, left, top);
    wlr_scene_buffer_set_dest_size(
        m_node, static_cast<int>(std::ceil(x + width)) - left, static_cast<int>(std::ceil(y + height)) - top
    );
    const wlr_fbox exact{x - left, y - top, width, height};
    wlr_scene_buffer_set_exact_box(m_node, &exact);
    // A lock that came meanwhile raised its own layers.
    wlr_scene_node_raise_to_top(&m_node->node);
  }

} // namespace andromeda
