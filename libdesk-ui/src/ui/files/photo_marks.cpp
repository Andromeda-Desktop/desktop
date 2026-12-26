#include "ui/files/photo_marks.h"

#include <algorithm>
#include <array>
#include <cairo.h>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <pango/pangocairo.h>

using photo_edit::Mark;
using photo_edit::Picture;
using photo_edit::Point;
using photo_edit::Recipe;
using photo_edit::Size;
using Kind = photo_edit::Mark::Kind;

namespace {
  constexpr float kMarkerWide = 4.0F; // times the pen's width
  constexpr double kMarkerAlpha = 0.45;
  constexpr double kFont = 100.0; // texts are measured at this size and scaled

  struct Free {
    void operator()(cairo_surface_t* p) const { cairo_surface_destroy(p); }
    void operator()(cairo_t* p) const { cairo_destroy(p); }
    void operator()(PangoLayout* p) const { g_object_unref(p); }
  };
  using Surface = std::unique_ptr<cairo_surface_t, Free>;
  using Context = std::unique_ptr<cairo_t, Free>;
  using Layout = std::unique_ptr<PangoLayout, Free>;

  Layout layoutOf(cairo_t* cr, const std::string& text) {
    Layout layout(pango_cairo_create_layout(cr));
    cairo_font_options_t* options = cairo_font_options_create();
    // Unhinted: a text takes the same share of the photo on screen and in the file.
    cairo_font_options_set_hint_metrics(options, CAIRO_HINT_METRICS_OFF);
    cairo_font_options_set_hint_style(options, CAIRO_HINT_STYLE_NONE);
    pango_cairo_context_set_font_options(pango_layout_get_context(layout.get()), options);
    cairo_font_options_destroy(options);
    PangoFontDescription* font = pango_font_description_new();
    pango_font_description_set_family(font, "sans-serif");
    pango_font_description_set_weight(font, PANGO_WEIGHT_SEMIBOLD);
    pango_font_description_set_absolute_size(font, kFont * PANGO_SCALE);
    pango_layout_set_font_description(layout.get(), font);
    pango_font_description_free(font);
    pango_layout_set_text(layout.get(), text.c_str(), static_cast<int>(text.size()));
    return layout;
  }

  void ink(cairo_t* cr, std::uint32_t rgb, double alpha = 1.0) {
    cairo_set_source_rgba(cr, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, alpha);
  }

  void box(cairo_t* cr, double x, double y, double w, double h, double r) {
    r = std::min({r, w / 2, h / 2});
    constexpr double q = std::numbers::pi / 2;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -q, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, q);
    cairo_arc(cr, x + r, y + h - r, r, q, 2 * q);
    cairo_arc(cr, x + r, y + r, r, 2 * q, 3 * q);
    cairo_close_path(cr);
  }

  // Through the middles between the points, so a hand's corners come out round.
  void line(cairo_t* cr, const std::vector<Point>& points) {
    cairo_move_to(cr, points.front().x, points.front().y);
    Point at = points.front();
    for (std::size_t i = 1; i + 1 < points.size(); ++i) {
      const Point& bend = points[i];
      const Point to{.x = (bend.x + points[i + 1].x) / 2.0F, .y = (bend.y + points[i + 1].y) / 2.0F};
      cairo_curve_to(cr, at.x + ((bend.x - at.x) * 2 / 3), at.y + ((bend.y - at.y) * 2 / 3), to.x + ((bend.x - to.x) * 2 / 3),
                     to.y + ((bend.y - to.y) * 2 / 3), to.x, to.y);
      at = to;
    }
    cairo_line_to(cr, points.back().x, points.back().y);
  }

  float lineWidth(const Mark& mark) { return mark.kind == Kind::Marker ? mark.size * kMarkerWide : mark.size; }

  // The two arms of an arrow's head, from its tip.
  std::array<Point, 2> arms(const Mark& mark) {
    const Point& tail = mark.points[0];
    const Point& tip = mark.points[1];
    const float dx = tip.x - tail.x;
    const float dy = tip.y - tail.y;
    const float length = std::max(1e-6F, std::hypot(dx, dy));
    const float arm = std::min(length * 0.6F, (mark.size * 4.0F) + 0.008F);
    const Point back{.x = -dx / length * arm, .y = -dy / length * arm};
    const auto by = [&](float degrees) {
      const Point p = photo_marks::turned(back, degrees);
      return Point{.x = tip.x + p.x, .y = tip.y + p.y};
    };
    return {by(36.0F), by(-36.0F)};
  }

  float away(Point p, Point a, Point b) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float square = (dx * dx) + (dy * dy);
    const float t = square <= 0.0F ? 0.0F : std::clamp((((p.x - a.x) * dx) + ((p.y - a.y) * dy)) / square, 0.0F, 1.0F);
    return std::hypot(p.x - a.x - (dx * t), p.y - a.y - (dy * t));
  }
} // namespace

namespace photo_marks {

  Point turned(Point p, float degrees) {
    const float a = degrees * std::numbers::pi_v<float> / 180.0F;
    return {.x = (p.x * std::cos(a)) - (p.y * std::sin(a)), .y = (p.x * std::sin(a)) + (p.y * std::cos(a))};
  }

  Point halfOf(const Mark& mark) {
    if (mark.framed()) {
      return mark.points[1];
    }
    if (mark.kind != Kind::Text) {
      return {};
    }
    const Surface surface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1));
    const Context cr(cairo_create(surface.get()));
    const Layout layout = layoutOf(cr.get(), mark.text);
    PangoRectangle size{};
    pango_layout_get_extents(layout.get(), nullptr, &size);
    const float unit = mark.size / static_cast<float>(kFont * PANGO_SCALE) / 2.0F;
    return {.x = static_cast<float>(size.width) * unit, .y = static_cast<float>(size.height) * unit};
  }

  Point middleOf(const Mark& mark) {
    if (mark.framed() || mark.kind == Kind::Text) {
      return mark.points[0];
    }
    const auto [left, right] = std::ranges::minmax(mark.points, {}, &Point::x);
    const auto [top, bottom] = std::ranges::minmax(mark.points, {}, &Point::y);
    return {.x = (left.x + right.x) / 2.0F, .y = (top.y + bottom.y) / 2.0F};
  }

  std::array<Point, 4> cornersOf(const Mark& mark) {
    const Point middle = middleOf(mark);
    Point half = halfOf(mark);
    if (!mark.framed() && mark.kind != Kind::Text) {
      for (const Point& p : mark.points) {
        half = {.x = std::max(half.x, std::abs(p.x - middle.x)), .y = std::max(half.y, std::abs(p.y - middle.y))};
      }
    }
    std::array<Point, 4> out{{{-half.x, -half.y}, {half.x, -half.y}, {half.x, half.y}, {-half.x, half.y}}};
    for (Point& p : out) {
      p = turned(p, mark.degrees);
      p = {.x = p.x + middle.x, .y = p.y + middle.y};
    }
    return out;
  }

  void move(Mark& mark, float dx, float dy) {
    for (std::size_t i = 0; i < mark.points.size(); ++i) {
      if (!mark.framed() || i == 0) {
        mark.points[i].x += dx;
        mark.points[i].y += dy;
      }
    }
  }

  int markAt(const std::vector<Mark>& marks, Point p, float reach, bool hiding) {
    for (std::size_t n = marks.size(); n-- > 0;) {
      const Mark& mark = marks[n];
      if (mark.hides() != hiding) {
        continue;
      }
      if (mark.framed() || mark.kind == Kind::Text) {
        const Point middle = middleOf(mark);
        const Point half = halfOf(mark);
        const Point in = turned({.x = p.x - middle.x, .y = p.y - middle.y}, -mark.degrees);
        const float ex = std::abs(in.x) - half.x;
        const float ey = std::abs(in.y) - half.y;
        const bool inside = ex <= reach && ey <= reach;
        // A drawn box is caught by its line, so what stands inside it can be reached.
        if (inside && (mark.kind != Kind::Box || std::max(ex, ey) >= -reach - (mark.size / 2.0F))) {
          return static_cast<int>(n);
        }
        continue;
      }
      for (std::size_t i = 0; i < mark.points.size(); ++i) {
        if (away(p, mark.points[i == 0 ? 0 : i - 1], mark.points[i]) <= reach + (lineWidth(mark) / 2.0F)) {
          return static_cast<int>(n);
        }
      }
    }
    return -1;
  }

  Area areaOf(const Mark& mark, View view) {
    std::vector<Point> reach;
    float around = lineWidth(mark) / 2.0F;
    if (mark.framed() || mark.kind == Kind::Text) {
      const auto corners = cornersOf(mark);
      reach.assign(corners.begin(), corners.end());
      around = mark.hides() ? 0.0F : mark.kind == Kind::Text ? mark.size / 5.0F : around; // letters may stand out of their line
    } else {
      reach = mark.points;
      if (mark.kind == Kind::Arrow) {
        const auto head = arms(mark);
        reach.insert(reach.end(), head.begin(), head.end());
      }
    }
    float left = std::numeric_limits<float>::max();
    float top = left;
    float right = -left;
    float bottom = -left;
    for (const Point& p : reach) {
      const Point at = turned(p, view.degrees);
      left = std::min(left, at.x - around);
      right = std::max(right, at.x + around);
      top = std::min(top, at.y - around);
      bottom = std::max(bottom, at.y + around);
    }
    const auto low = [&](float v) { return static_cast<int>(std::floor(v * view.scale)) - 1; };
    const auto high = [&](float v) { return static_cast<int>(std::ceil(v * view.scale)) + 1; };
    return {.x = low(left), .y = low(top), .width = high(right) - low(left), .height = high(bottom) - low(top)};
  }

  std::vector<std::uint8_t> drawn(const Mark& mark, View view, Area area) {
    std::vector<std::uint8_t> out(static_cast<std::size_t>(std::max(0, area.width)) * static_cast<std::size_t>(std::max(0, area.height)) * 4);
    if (out.empty() || mark.kind == Kind::Blur || area.width > kMostSide || area.height > kMostSide) {
      return {};
    }
    const Surface surface(cairo_image_surface_create_for_data(out.data(), CAIRO_FORMAT_ARGB32, area.width, area.height, area.width * 4));
    const Context context(cairo_create(surface.get()));
    cairo_t* cr = context.get();
    cairo_translate(cr, -area.x, -area.y);
    cairo_rotate(cr, view.degrees * std::numbers::pi / 180.0);
    cairo_scale(cr, view.scale, view.scale);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_width(cr, lineWidth(mark));
    const Point middle = middleOf(mark);
    const Point half = halfOf(mark);
    switch (mark.kind) {
    case Kind::Pen:
    case Kind::Marker:
      ink(cr, mark.ink, mark.kind == Kind::Marker ? kMarkerAlpha : 1.0);
      line(cr, mark.points);
      cairo_stroke(cr);
      break;
    case Kind::Arrow: {
      const auto head = arms(mark);
      const Point& tip = mark.points[1];
      ink(cr, mark.ink);
      cairo_move_to(cr, mark.points[0].x, mark.points[0].y);
      cairo_line_to(cr, tip.x, tip.y);
      cairo_move_to(cr, head[0].x, head[0].y);
      cairo_line_to(cr, tip.x, tip.y);
      cairo_line_to(cr, head[1].x, head[1].y);
      cairo_stroke(cr);
      break;
    }
    case Kind::Box:
    case Kind::Solid:
      cairo_translate(cr, middle.x, middle.y);
      cairo_rotate(cr, mark.degrees * std::numbers::pi / 180.0);
      box(cr, -half.x, -half.y, 2 * half.x, 2 * half.y, mark.kind == Kind::Box ? mark.size * 1.5 : kCorner);
      ink(cr, mark.ink);
      mark.kind == Kind::Box ? cairo_stroke(cr) : cairo_fill(cr);
      break;
    case Kind::Text: {
      cairo_translate(cr, middle.x, middle.y);
      cairo_rotate(cr, mark.degrees * std::numbers::pi / 180.0);
      cairo_translate(cr, -half.x, -half.y);
      cairo_scale(cr, mark.size / kFont, mark.size / kFont);
      const Layout layout = layoutOf(cr, mark.text);
      // A faint dark edge keeps a light text readable on a light sky, and the other way round.
      const int light = static_cast<int>((mark.ink >> 16) & 255) + static_cast<int>((mark.ink >> 8) & 255) + static_cast<int>(mark.ink & 255);
      ink(cr, light > 380 ? 0x000000 : 0xFFFFFF, 0.22);
      pango_cairo_layout_path(cr, layout.get());
      cairo_set_line_width(cr, kFont * 0.09);
      cairo_stroke(cr);
      ink(cr, mark.ink);
      cairo_move_to(cr, 0, 0);
      pango_cairo_show_layout(cr, layout.get());
      break;
    }
    case Kind::Blur: break;
    }
    cairo_surface_flush(surface.get());
    if (cairo_status(cr) != CAIRO_STATUS_SUCCESS || cairo_surface_status(surface.get()) != CAIRO_STATUS_SUCCESS) {
      return {};
    }
    return out;
  }

  namespace {
    constexpr float kLongest = 6.0F; // colours along a blur's longer side
    constexpr int kStep = 8;         // pixels of the picture per colour

    struct Grid {
      int columns = 0;
      int rows = 0;
      std::vector<std::array<float, 4>> colours;
    };
    Grid gridFor(float width, float height) {
      const float longer = std::max({width, height, 1e-6F});
      Grid out{.columns = std::max(2, static_cast<int>(std::lround(kLongest * width / longer))),
               .rows = std::max(2, static_cast<int>(std::lround(kLongest * height / longer))), .colours = {}};
      out.colours.resize(static_cast<std::size_t>(out.columns) * static_cast<std::size_t>(out.rows));
      return out;
    }

    // A cubic B-spline over the colours: no edges between them.
    Picture smoothed(const Grid& grid) {
      const auto weights = [](float t) {
        const float t2 = t * t;
        const float t3 = t2 * t;
        return std::array{(1.0F - (3.0F * t) + (3.0F * t2) - t3) / 6.0F, (4.0F - (6.0F * t2) + (3.0F * t3)) / 6.0F,
                          (1.0F + (3.0F * t) + (3.0F * t2) - (3.0F * t3)) / 6.0F, t3 / 6.0F};
      };
      Picture out{.rgba = {}, .width = grid.columns * kStep, .height = grid.rows * kStep};
      out.rgba.reserve(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4);
      for (int y = 0; y < out.height; ++y) {
        const float at = ((static_cast<float>(y) + 0.5F) / kStep) - 0.5F;
        const auto wy = weights(at - std::floor(at));
        for (int x = 0; x < out.width; ++x) {
          const float across = ((static_cast<float>(x) + 0.5F) / kStep) - 0.5F;
          const auto wx = weights(across - std::floor(across));
          std::array<float, 4> sum{};
          for (int j = 0; j < 4; ++j) {
            const int row = std::clamp(static_cast<int>(std::floor(at)) + j - 1, 0, grid.rows - 1);
            for (int i = 0; i < 4; ++i) {
              const int column = std::clamp(static_cast<int>(std::floor(across)) + i - 1, 0, grid.columns - 1);
              const auto& colour = grid.colours[(static_cast<std::size_t>(row) * static_cast<std::size_t>(grid.columns)) + static_cast<std::size_t>(column)];
              for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += colour[c] * wx[static_cast<std::size_t>(i)] * wy[static_cast<std::size_t>(j)];
              }
            }
          }
          for (const float v : sum) {
            out.rgba.push_back(static_cast<std::uint8_t>(std::clamp(v + 0.5F, 0.0F, 255.0F)));
          }
        }
      }
      return out;
    }

    // True when the finished picture shows this place of the photo, `margin` away from anything hidden.
    bool shows(const Recipe& recipe, Point photo, Point at, float margin) {
      if (std::abs(at.x) > photo.x / 2.0F || std::abs(at.y) > photo.y / 2.0F) {
        return false;
      }
      const Point tilted = turned(at, recipe.degrees);
      if (std::abs(tilted.x - (recipe.cx * photo.x)) > recipe.cw * photo.x / 2.0F || std::abs(tilted.y - (recipe.cy * photo.y)) > recipe.ch * photo.y / 2.0F) {
        return false;
      }
      return std::ranges::none_of(recipe.marks, [&](const Mark& mark) {
        if (!mark.hides()) {
          return false;
        }
        const Point in = turned({.x = at.x - mark.points[0].x, .y = at.y - mark.points[0].y}, -mark.degrees);
        return std::abs(in.x) <= mark.points[1].x + margin && std::abs(in.y) <= mark.points[1].y + margin;
      });
    }
  } // namespace

  Picture softened(const Picture& photo) {
    Grid grid = gridFor(static_cast<float>(photo.width), static_cast<float>(photo.height));
    const Picture small = photo_edit::shrunk(photo.rgba.data(), {.width = photo.width, .height = photo.height}, grid.columns, grid.rows);
    for (std::size_t i = 0; i < grid.colours.size(); ++i) {
      std::ranges::copy_n(small.rgba.begin() + static_cast<std::ptrdiff_t>(i * 4), 4, grid.colours[i].begin());
    }
    return smoothed(grid);
  }

  Picture blurred(const std::uint8_t* rgba, Size photo, const Recipe& recipe, const Mark& mark) {
    constexpr int kAround = 64; // places along its edge
    constexpr int kDeep = 6;    // samples at each, going outward
    const Size whole = photo_edit::turnedSize(photo, recipe.turns);
    const auto side = static_cast<float>(std::max({whole.width, whole.height, 1}));
    const Point size{.x = static_cast<float>(whole.width) / side, .y = static_cast<float>(whole.height) / side};
    const Point half = mark.points[1];
    const float gap = 2.0F / side; // the pixel on the edge, and the one a straightened photo mixes it with
    const float band = std::max(4.0F / side, std::min(half.x, half.y) * 0.4F);

    struct Place {
      Point at; // in the mark's own turn, from its middle
      std::array<float, 4> colour{};
    };
    std::vector<Place> places;
    for (int i = 0; i < kAround; ++i) {
      // Along the four sides, as many places on each as it is long.
      float along = static_cast<float>(i) / kAround * 4.0F * (half.x + half.y);
      Point edge;
      Point out;
      if (along < 2.0F * half.x) {
        edge = {.x = along - half.x, .y = -half.y};
        out = {.x = 0.0F, .y = -1.0F};
      } else if ((along -= 2.0F * half.x) < 2.0F * half.y) {
        edge = {.x = half.x, .y = along - half.y};
        out = {.x = 1.0F, .y = 0.0F};
      } else if ((along -= 2.0F * half.y) < 2.0F * half.x) {
        edge = {.x = half.x - along, .y = half.y};
        out = {.x = 0.0F, .y = 1.0F};
      } else {
        along -= 2.0F * half.x;
        edge = {.x = -half.x, .y = half.y - along};
        out = {.x = -1.0F, .y = 0.0F};
      }
      std::array<float, 4> sum{};
      int seen = 0;
      for (int deep = 0; deep < kDeep; ++deep) {
        const float away = gap * 1.5F + (band * static_cast<float>(deep) / kDeep);
        const Point in = turned({.x = edge.x + (out.x * away), .y = edge.y + (out.y * away)}, mark.degrees);
        const Point at{.x = in.x + mark.points[0].x, .y = in.y + mark.points[0].y};
        if (!shows(recipe, size, at, gap)) {
          continue;
        }
        const int x = std::clamp(static_cast<int>((at.x + (size.x / 2.0F)) * side), 0, whole.width - 1);
        const int y = std::clamp(static_cast<int>((at.y + (size.y / 2.0F)) * side), 0, whole.height - 1);
        const std::uint8_t* p = rgba + (photo_edit::pixelAt(photo, recipe, x, y) * 4);
        for (std::size_t c = 0; c < 3; ++c) {
          sum[c] += static_cast<float>(p[c]) * static_cast<float>(p[3]);
        }
        sum[3] += static_cast<float>(p[3]);
        ++seen;
      }
      if (sum[3] > 0.0F) {
        places.push_back({.at = edge, .colour = {sum[0] / sum[3], sum[1] / sum[3], sum[2] / sum[3], sum[3] / static_cast<float>(seen)}});
      }
    }

    Grid grid = gridFor(half.x, half.y);
    for (int row = 0; row < grid.rows; ++row) {
      for (int column = 0; column < grid.columns; ++column) {
        const Point at{.x = (((static_cast<float>(column) + 0.5F) / static_cast<float>(grid.columns) * 2.0F) - 1.0F) * half.x,
                       .y = (((static_cast<float>(row) + 0.5F) / static_cast<float>(grid.rows) * 2.0F) - 1.0F) * half.y};
        std::array<float, 4> colour{128.0F, 128.0F, 128.0F, 255.0F}; // nothing around it shows: plain grey
        float weight = 0.0F;
        for (const Place& place : places) {
          const float dx = place.at.x - at.x;
          const float dy = place.at.y - at.y;
          const float near = 1.0F / ((dx * dx) + (dy * dy) + 1e-9F);
          for (std::size_t c = 0; c < 4; ++c) {
            colour[c] = weight == 0.0F ? place.colour[c] : colour[c] + ((place.colour[c] - colour[c]) * near / (weight + near));
          }
          weight += near;
        }
        // Soft light and dark spots, the same in every blur, so it looks like frosted glass and not like an empty wall.
        const float spot = static_cast<float>(((column * 5) + (row * 3) + (column * row)) % 7) - 3.0F;
        for (std::size_t c = 0; c < 3; ++c) {
          colour[c] = std::clamp(colour[c] + (spot * 5.0F), 0.0F, 255.0F);
        }
        grid.colours[(static_cast<std::size_t>(row) * static_cast<std::size_t>(grid.columns)) + static_cast<std::size_t>(column)] = colour;
      }
    }
    return smoothed(grid);
  }

  void lightBlurred(Picture& blurred, const Recipe& recipe, const Mark& mark) {
    const auto light = photo_edit::light(recipe.grade);
    std::vector<std::pair<photo_edit::FineLight, float>> parts;
    for (const photo_edit::Part& part : recipe.parts) {
      if (part.grade == photo_edit::Grade{} || part.mask == nullptr || part.mask->cover.empty()) {
        continue;
      }
      const Size untouched{.width = part.mask->width, .height = part.mask->height};
      const Size whole = photo_edit::turnedSize(untouched, recipe.turns);
      const auto longer = static_cast<float>(std::max(whole.width, whole.height));
      constexpr int kSamples = 16;
      float sum = 0.0F;
      for (int i = 0; i < kSamples * kSamples; ++i) {
        const auto along = [](int n) { return ((static_cast<float>(n) + 0.5F) * 2.0F / static_cast<float>(kSamples)) - 1.0F; };
        const Point in = turned({.x = along(i % kSamples) * mark.points[1].x, .y = along(i / kSamples) * mark.points[1].y}, mark.degrees);
        const auto cell = [&](float v, int side) { return std::clamp(static_cast<int>((v * longer) + (static_cast<float>(side) / 2.0F)), 0, side - 1); };
        sum += part.mask->cover[photo_edit::pixelAt(untouched, recipe, cell(mark.points[0].x + in.x, whole.width), cell(mark.points[0].y + in.y, whole.height))];
      }
      parts.emplace_back(photo_edit::FineLight(part.grade), sum / static_cast<float>(kSamples * kSamples * 255));
    }
    if (parts.empty()) {
      photo_edit::applyLight(blurred.rgba.data(), blurred.rgba.data(), blurred.rgba.size() / 4, light);
      return;
    }
    const photo_edit::FineLight whole(recipe.grade);
    for (std::size_t i = 0; i + 3 < blurred.rgba.size(); i += 4) {
      std::array<float, 3> colour{};
      for (std::size_t c = 0; c < 3; ++c) {
        colour[c] = static_cast<float>(blurred.rgba[i + c]) / 255.0F;
      }
      colour = whole(colour);
      for (const auto& [with, cover] : parts) {
        const auto lit = with(colour);
        for (std::size_t c = 0; c < 3; ++c) {
          colour[c] += (lit[c] - colour[c]) * cover;
        }
      }
      for (std::size_t c = 0; c < 3; ++c) {
        blurred.rgba[i + c] = static_cast<std::uint8_t>(std::clamp((colour[c] * 255.0F) + 0.5F, 0.0F, 255.0F));
      }
    }
  }

  Picture finished(const std::uint8_t* rgba, Size photo, const Recipe& recipe, photo_edit::Beyond beyond) {
    Picture out = photo_edit::render(rgba, photo, recipe, 0, beyond);
    if (recipe.marks.empty() || out.rgba.empty()) {
      return out;
    }
    const Size whole = photo_edit::turnedSize(photo, recipe.turns);
    const View view{.scale = static_cast<float>(std::max(whole.width, whole.height)), .degrees = recipe.degrees};
    // The photo's middle in the cropped picture.
    const int middleX = static_cast<int>(std::lround((static_cast<float>(out.width) / 2.0F) - (recipe.cx * static_cast<float>(whole.width))));
    const int middleY = static_cast<int>(std::lround((static_cast<float>(out.height) / 2.0F) - (recipe.cy * static_cast<float>(whole.height))));
    // Blurs first: they are part of the photo, everything else lies on it.
    for (const bool blurs : {true, false}) {
      for (const Mark& mark : recipe.marks) {
        if ((mark.kind == Kind::Blur) != blurs) {
          continue;
        }
        Area area = areaOf(mark, view);
        const int left = std::max(area.x, -middleX);
        const int top = std::max(area.y, -middleY);
        area = {.x = left, .y = top, .width = std::min(area.x + area.width, out.width - middleX) - left,
                .height = std::min(area.y + area.height, out.height - middleY) - top};
        if (area.width <= 0 || area.height <= 0) {
          continue;
        }
        const auto pixel = [&](int x, int y) {
          return out.rgba.data() + (((static_cast<std::size_t>(area.y + middleY + y) * static_cast<std::size_t>(out.width)) + static_cast<std::size_t>(area.x + middleX + x)) * 4);
        };
        if (blurs) {
          Picture small = blurred(rgba, photo, recipe, mark);
          lightBlurred(small, recipe, mark);
          const Point middle = turned(mark.points[0], recipe.degrees);
          const Point half{.x = mark.points[1].x * view.scale, .y = mark.points[1].y * view.scale};
          const float corner = std::min({kCorner * view.scale, half.x, half.y});
          for (int y = 0; y < area.height; ++y) {
            for (int x = 0; x < area.width; ++x) {
              const Point in = turned({.x = static_cast<float>(area.x + x) + 0.5F - (middle.x * view.scale), .y = static_cast<float>(area.y + y) + 0.5F - (middle.y * view.scale)},
                                      -mark.degrees - recipe.degrees);
              const float ex = std::abs(in.x) - half.x + corner;
              const float ey = std::abs(in.y) - half.y + corner;
              const float distance = std::hypot(std::max(ex, 0.0F), std::max(ey, 0.0F)) + std::min(std::max(ex, ey), 0.0F) - corner;
              const float cover = std::clamp(0.5F - distance, 0.0F, 1.0F);
              if (cover <= 0.0F) {
                continue;
              }
              const float sx = std::clamp((((in.x / half.x) + 1.0F) / 2.0F * static_cast<float>(small.width)) - 0.5F, 0.0F, static_cast<float>(small.width - 1));
              const float sy = std::clamp((((in.y / half.y) + 1.0F) / 2.0F * static_cast<float>(small.height)) - 0.5F, 0.0F, static_cast<float>(small.height - 1));
              const int x0 = std::min(static_cast<int>(sx), small.width - 2);
              const int y0 = std::min(static_cast<int>(sy), small.height - 2);
              const float fx = sx - static_cast<float>(x0);
              const float fy = sy - static_cast<float>(y0);
              const std::uint8_t* s = small.rgba.data() + (((static_cast<std::size_t>(y0) * static_cast<std::size_t>(small.width)) + static_cast<std::size_t>(x0)) * 4);
              const std::uint8_t* below = s + (static_cast<std::size_t>(small.width) * 4);
              std::uint8_t* o = pixel(x, y);
              for (std::size_t c = 0; c < 4; ++c) {
                const float v = (((s[c] * (1.0F - fx)) + (s[c + 4] * fx)) * (1.0F - fy)) + (((below[c] * (1.0F - fx)) + (below[c + 4] * fx)) * fy);
                o[c] = static_cast<std::uint8_t>(std::clamp((v * cover) + (static_cast<float>(o[c]) * (1.0F - cover)) + 0.5F, 0.0F, 255.0F));
              }
            }
          }
          continue;
        }
        // A very wide photo in pieces: cairo has a widest picture.
        for (int down = 0; down < area.height; down += kMostSide) {
          for (int across = 0; across < area.width; across += kMostSide) {
            const Area piece{.x = area.x + across, .y = area.y + down, .width = std::min(kMostSide, area.width - across), .height = std::min(kMostSide, area.height - down)};
            const auto marks = drawn(mark, view, piece);
            if (marks.empty()) {
              return {};
            }
            const std::uint8_t* s = marks.data();
            for (int y = 0; y < piece.height; ++y) {
              std::uint8_t* o = pixel(across, down + y);
              for (int x = 0; x < piece.width; ++x, s += 4, o += 4) {
                const unsigned a = s[3];
                if (a == 0) {
                  continue;
                }
                const unsigned under = o[3] * (255 - a) / 255; // what still shows of the pixel below
                const unsigned all = a + under;
                for (std::size_t c = 0; c < 3; ++c) {
                  o[c] = static_cast<std::uint8_t>(std::min(255U, ((s[2 - c] * 255U) + (o[c] * under) + (all / 2)) / all));
                }
                o[3] = static_cast<std::uint8_t>(all);
              }
            }
          }
        }
      }
    }
    return out;
  }

} // namespace photo_marks
