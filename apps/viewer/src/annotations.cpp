#include "annotations.h"

#include "protocols/async_file_writer.h"

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <glib.h>
#include <pango/pangocairo.h>
#include <sys/mman.h>
#include <unistd.h>

namespace viewer::annot {

  namespace {
    void putU32(std::vector<std::uint8_t>& out, std::uint32_t v) {
      for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
      }
    }
    void putF32(std::vector<std::uint8_t>& out, float v) {
      std::uint32_t bits = 0;
      std::memcpy(&bits, &v, sizeof(bits));
      putU32(out, bits);
    }
    void putRect(std::vector<std::uint8_t>& out, const RectF& r) {
      for (const float v : {r.x0, r.y0, r.x1, r.y1}) {
        putF32(out, v);
      }
    }
    void putName(std::vector<std::uint8_t>& out, const std::string& name) {
      constexpr std::size_t kLongest = 256; // as the helper takes it
      const std::string_view cut(name.data(), name.size() <= kLongest ? name.size() : 0);
      putU32(out, static_cast<std::uint32_t>(cut.size()));
      out.insert(out.end(), cut.begin(), cut.end());
    }
  } // namespace

  std::vector<std::uint8_t> wordsBody(const std::vector<RectF>& rects) {
    std::vector<std::uint8_t> out;
    putU32(out, static_cast<std::uint32_t>(rects.size()));
    for (const RectF& r : rects) {
      putRect(out, r);
    }
    return out;
  }

  std::vector<std::uint8_t> noteBody(Point at, const std::string& author, const std::string& text) {
    std::vector<std::uint8_t> out;
    putF32(out, at.x);
    putF32(out, at.y);
    putName(out, author);
    out.insert(out.end(), text.begin(), text.end());
    return out;
  }

  std::vector<std::uint8_t> shapeBody(const RectF& ends, float pen) {
    std::vector<std::uint8_t> out;
    putRect(out, ends);
    putF32(out, pen);
    return out;
  }

  std::vector<std::uint8_t> answerBody(const std::string& author, const std::string& text) {
    std::vector<std::uint8_t> out;
    putName(out, author);
    out.insert(out.end(), text.begin(), text.end());
    return out;
  }

  std::vector<std::uint8_t> inkBody(const std::vector<Stroke>& strokes, float pen) {
    std::vector<std::uint8_t> out;
    putF32(out, pen);
    putU32(out, static_cast<std::uint32_t>(strokes.size()));
    for (const Stroke& s : strokes) {
      putU32(out, static_cast<std::uint32_t>(s.size()));
      for (const Point& p : s) {
        putF32(out, p.x);
        putF32(out, p.y);
      }
    }
    return out;
  }

  std::vector<std::uint8_t> lookBytes(const Look& look) {
    std::vector<std::uint8_t> out;
    putF32(out, look.size);
    for (const std::uint32_t v : {look.rgb, look.font, (look.bold ? 1U : 0U) | (look.italic ? 2U : 0U),
                                  static_cast<std::uint32_t>(look.family.size())}) {
      putU32(out, v);
    }
    out.insert(out.end(), look.family.begin(), look.family.end());
    return out;
  }

  std::optional<LineLook> readLook(std::span<const std::uint8_t> bytes) {
    struct Record {
      float baseline, size;
      std::uint32_t rgb, font, flags, family;
    } r;
    if (bytes.size() < sizeof(r)) {
      return std::nullopt;
    }
    std::memcpy(&r, bytes.data(), sizeof(r));
    if (r.family > bytes.size() - sizeof(r) || !(r.size >= 1.0F && r.size <= 400.0F)) {
      return std::nullopt;
    }
    const auto family = bytes.subspan(sizeof(r), r.family);
    return LineLook{.look = {.size = r.size, .rgb = r.rgb & 0xFFFFFF, .font = r.font, .bold = (r.flags & 1) != 0,
                             .italic = (r.flags & 2) != 0, .family = {family.begin(), family.end()}},
                    .baseline = std::isfinite(r.baseline) ? std::optional(r.baseline) : std::nullopt};
  }

  std::vector<std::uint8_t> textBody(Point at, const Look& look, const std::string& text) {
    std::vector<std::uint8_t> out;
    putF32(out, at.x);
    putF32(out, at.y);
    const auto how = lookBytes(look);
    out.insert(out.end(), how.begin(), how.end());
    out.insert(out.end(), text.begin(), text.end());
    return out;
  }

  std::vector<std::uint8_t> stampBody(RectF box, std::uint32_t width, std::uint32_t height,
                                      const std::vector<std::uint8_t>& pixels) {
    std::vector<std::uint8_t> out;
    putRect(out, box);
    putU32(out, width);
    putU32(out, height);
    out.insert(out.end(), pixels.begin(), pixels.end());
    return out;
  }

  int sealedMemfd(const std::vector<std::uint8_t>& bytes) {
    const int fd = memfd_create("viewer-annot", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) {
      return -1;
    }
    std::size_t done = 0;
    while (done < bytes.size()) {
      const ssize_t n = write(fd, bytes.data() + done, bytes.size() - done);
      if (n <= 0) {
        close(fd);
        return -1;
      }
      done += static_cast<std::size_t>(n);
    }
    // The helper reads from offset 0 of its own copy of the fd.
    lseek(fd, 0, SEEK_SET);
    fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL);
    return fd;
  }

  Signature turned(const Signature& image, int quarters) {
    const int turn = quarters & 3;
    const std::size_t w = image.width;
    const std::size_t h = image.height;
    Signature out{turn % 2 == 1 ? image.height : image.width, turn % 2 == 1 ? image.width : image.height,
                  std::vector<std::uint8_t>(image.pixels.size())};
    for (std::size_t y = 0; y < h; ++y) {
      for (std::size_t x = 0; x < w; ++x) {
        const std::size_t toX = turn == 0 ? x : turn == 1 ? h - 1 - y : turn == 2 ? w - 1 - x : y;
        const std::size_t toY = turn == 0 ? y : turn == 1 ? x : turn == 2 ? h - 1 - y : w - 1 - x;
        std::memcpy(out.pixels.data() + (toY * out.width + toX) * 4, image.pixels.data() + (y * w + x) * 4, 4);
      }
    }
    return out;
  }

  namespace {
    std::filesystem::path signatureFolder() {
      return std::filesystem::path(g_get_user_data_dir()) / "andromeda" / "signatures";
    }

    std::filesystem::path newSignaturePath(const std::filesystem::path& folder) {
      for (int i = 1;; ++i) {
        std::error_code ec;
        std::filesystem::path path = folder / (std::to_string(i) + ".png");
        if (!std::filesystem::exists(path, ec)) {
          return path;
        }
      }
    }
  } // namespace

  std::vector<std::filesystem::path> signatures() {
    std::error_code ec;
    const std::filesystem::path folder = signatureFolder();
    if (const auto old = folder.parent_path() / "signature.png"; std::filesystem::exists(old, ec)) {
      std::filesystem::create_directories(folder, ec);
      std::filesystem::rename(old, newSignaturePath(folder), ec);
    }
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> found;
    for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
      if (entry.path().extension() == ".png") {
        found.emplace_back(entry.last_write_time(ec), entry.path());
      }
    }
    std::ranges::sort(found, std::greater{});
    std::vector<std::filesystem::path> out;
    for (auto& [time, path] : found) {
      out.push_back(std::move(path));
    }
    return out;
  }

  void useSignature(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ec);
  }

  void removeSignature(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }

  std::optional<Signature> loadSignature(const std::filesystem::path& path) {
    cairo_surface_t* png = cairo_image_surface_create_from_png(path.c_str());
    if (cairo_surface_status(png) != CAIRO_STATUS_SUCCESS) {
      cairo_surface_destroy(png);
      return std::nullopt;
    }
    const int w = cairo_image_surface_get_width(png);
    const int h = cairo_image_surface_get_height(png);
    // Repaint into ARGB32 so the stride is width * 4 whatever format the PNG had.
    cairo_surface_t* argb = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t* cr = cairo_create(argb);
    cairo_set_source_surface(cr, png, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(argb);
    Signature sig{static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), {}};
    const int stride = cairo_image_surface_get_stride(argb);
    const unsigned char* data = cairo_image_surface_get_data(argb);
    sig.pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    for (int y = 0; y < h; ++y) {
      std::memcpy(sig.pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4,
                  data + static_cast<std::ptrdiff_t>(y) * stride, static_cast<std::size_t>(w) * 4);
    }
    cairo_surface_destroy(argb);
    cairo_surface_destroy(png);
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048) {
      return std::nullopt;
    }
    return sig;
  }

  namespace {
    // Black on transparent, drawn by `draw`; empty when it does not fit the helper's limit or cannot be drawn.
    template <typename Draw> Signature drawn(std::uint32_t width, std::uint32_t height, Draw draw) {
      if (width == 0 || height == 0 || width > 2048 || height > 2048) {
        return {};
      }
      Signature image{width, height, std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 4)};
      cairo_surface_t* surface = cairo_image_surface_create_for_data(
          image.pixels.data(), CAIRO_FORMAT_ARGB32, static_cast<int>(width), static_cast<int>(height), static_cast<int>(width * 4));
      cairo_t* cr = cairo_create(surface);
      cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
      draw(cr);
      const bool done = cairo_status(cr) == CAIRO_STATUS_SUCCESS;
      cairo_destroy(cr);
      cairo_surface_flush(surface);
      cairo_surface_destroy(surface);
      return done ? std::move(image) : Signature{};
    }

    // The line through the points as a pen leaves it: a curve that is thinner where the hand was fast.
    void penStroke(cairo_t* cr, const Stroke& s) {
      constexpr float kThick = 3.4F;
      constexpr float kThin = 1.6F;
      constexpr float kFast = 22.0F; // px between two points of a fast hand
      const auto at = [&](std::ptrdiff_t i) { return s[static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(i, 0, std::ssize(s) - 1))]; };
      const auto dot = [cr](float x, float y, float width) {
        cairo_new_sub_path(cr);
        cairo_arc(cr, x, y, width / 2.0F, 0.0, 6.28318530718);
      };
      float width = kThick;
      dot(s.front().x, s.front().y, width);
      for (std::ptrdiff_t i = 0; i + 1 < std::ssize(s); ++i) {
        const Point a = at(i - 1);
        const Point b = at(i);
        const Point c = at(i + 1);
        const Point d = at(i + 2);
        const float length = std::hypot(c.x - b.x, c.y - b.y);
        const float wanted = kThick - (kThick - kThin) * std::min(1.0F, length / kFast);
        const float next = width + (wanted - width) * 0.35F; // ink does not jump
        const int steps = std::max(1, static_cast<int>(std::ceil(length * 2.5F)));
        for (int k = 1; k <= steps; ++k) {
          const float t = static_cast<float>(k) / static_cast<float>(steps);
          // Catmull-Rom through b and c.
          const auto curve = [t](float p, float q, float r, float u) {
            return 0.5F * (2.0F * q + (r - p) * t + (2.0F * p - 5.0F * q + 4.0F * r - u) * t * t + (3.0F * q - p - 3.0F * r + u) * t * t * t);
          };
          dot(curve(a.x, b.x, c.x, d.x), curve(a.y, b.y, c.y, d.y), width + (next - width) * t);
        }
        width = next;
      }
      cairo_fill(cr);
    }
  } // namespace

  Signature drawSignature(const std::vector<Stroke>& strokes, std::uint32_t width, std::uint32_t height, float scale) {
    const auto px = [scale](std::uint32_t v) { return static_cast<std::uint32_t>(std::lround(static_cast<float>(v) * scale)); };
    return drawn(px(width), px(height), [&](cairo_t* cr) {
      cairo_scale(cr, scale, scale);
      for (const Stroke& s : strokes) {
        if (!s.empty()) {
          penStroke(cr, s);
        }
      }
    });
  }

  Signature typeSignature(const std::string& name, const std::string& family) {
    constexpr int kSize = 160; // px: sharp on paper at the size a signature has
    PangoFontMap* map = pango_cairo_font_map_new();
    PangoContext* context = pango_font_map_create_context(map);
    PangoLayout* layout = pango_layout_new(context);
    PangoFontDescription* font = pango_font_description_from_string(family.c_str());
    pango_font_description_set_absolute_size(font, static_cast<double>(kSize) * PANGO_SCALE);
    pango_font_description_set_style(font, PANGO_STYLE_ITALIC);
    pango_layout_set_font_description(layout, font);
    pango_layout_set_text(layout, name.c_str(), static_cast<int>(name.size()));
    PangoRectangle ink{};
    pango_layout_get_pixel_extents(layout, &ink, nullptr);
    const double fit = std::min(1.0, 2000.0 / std::max(1, std::max(ink.width, ink.height)));
    Signature image = drawn(static_cast<std::uint32_t>(std::ceil(ink.width * fit)) + 4,
                            static_cast<std::uint32_t>(std::ceil(ink.height * fit)) + 4, [&](cairo_t* cr) {
                              cairo_translate(cr, 2.0, 2.0);
                              cairo_scale(cr, fit, fit);
                              cairo_translate(cr, -ink.x, -ink.y);
                              pango_cairo_show_layout(cr, layout);
                            });
    pango_font_description_free(font);
    g_object_unref(layout);
    g_object_unref(context);
    g_object_unref(map);
    return trimmed(image);
  }

  Signature trimmed(const Signature& image) {
    std::uint32_t x0 = image.width;
    std::uint32_t y0 = image.height;
    std::uint32_t x1 = 0;
    std::uint32_t y1 = 0;
    for (std::uint32_t y = 0; y < image.height; ++y) {
      for (std::uint32_t x = 0; x < image.width; ++x) {
        if (image.pixels[(static_cast<std::size_t>(y) * image.width + x) * 4 + 3] != 0) {
          x0 = std::min(x0, x);
          x1 = std::max(x1, x + 1);
          y0 = std::min(y0, y);
          y1 = std::max(y1, y + 1);
        }
      }
    }
    if (x0 >= x1) {
      return {};
    }
    Signature out{x1 - x0, y1 - y0, {}};
    out.pixels.reserve(static_cast<std::size_t>(out.width) * out.height * 4);
    for (std::uint32_t y = y0; y < y1; ++y) {
      const auto row = image.pixels.begin() + (static_cast<std::ptrdiff_t>(y) * image.width + x0) * 4;
      out.pixels.insert(out.pixels.end(), row, row + static_cast<std::ptrdiff_t>(out.width) * 4);
    }
    return out;
  }

  std::filesystem::path saveSignature(const Signature& image) {
    if (image.pixels.empty()) {
      return {};
    }
    std::vector<std::uint8_t> pixels = image.pixels; // cairo wants them writable
    cairo_surface_t* surface = cairo_image_surface_create_for_data(
        pixels.data(), CAIRO_FORMAT_ARGB32, static_cast<int>(image.width), static_cast<int>(image.height),
        static_cast<int>(image.width * 4));
    std::string png;
    const bool encoded = cairo_surface_write_to_png_stream(
                             surface,
                             [](void* to, const unsigned char* bytes, unsigned length) {
                               static_cast<std::string*>(to)->append(reinterpret_cast<const char*>(bytes), length);
                               return CAIRO_STATUS_SUCCESS;
                             },
                             &png
                         )
        == CAIRO_STATUS_SUCCESS;
    cairo_surface_destroy(surface);
    std::error_code ec;
    const std::filesystem::path folder = signatureFolder();
    std::filesystem::create_directories(folder, ec);
    // Nobody else reads how this person signs.
    std::filesystem::permissions(folder, std::filesystem::perms::owner_all, ec);
    const std::filesystem::path path = newSignaturePath(folder);
    return encoded && andromeda::writeFileReplacing(path, png, {.synced = true}) ? path : std::filesystem::path{};
  }

} // namespace viewer::annot
