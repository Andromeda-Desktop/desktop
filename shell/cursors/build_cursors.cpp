// Draws the cursor sheets in this directory into Xcursor themes: DIR/Andromeda-<sheet>/cursors/<shape>.
// Usage: andromeda-build-cursors OUT_DIR SHEET.svg...
// A relative OUT_DIR is taken under $MESON_INSTALL_DESTDIR_PREFIX, so meson runs this as an install script.
// A sheet holds one <g id="SHAPE"> per shape on a 32x32 cell, where 1 unit is 1 px at cursor size 24.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <librsvg/rsvg.h>
#include <memory>
#include <regex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace {

  constexpr int kCell = 32;
  constexpr int kBaseSize = 24;
  // Every size Settings offers, and the fractional scales of 24 between them.
  constexpr std::array kSizes{24, 30, 32, 36, 48, 64, 72, 96};
  constexpr int kSpinFrames = 24;
  constexpr std::uint32_t kImageType = 0xfffd0002;

  struct Shape {
    std::string_view name;    // the CSS name, which is also what cursor-shape-v1 asks for
    std::string_view aliases; // other CSS names it stands for, then the X11 names old apps ask for
  };

  constexpr std::array kShapes{
      Shape{"default", "left_ptr arrow top_left_arrow"},
      Shape{"context-menu", ""},
      Shape{"help", "dnd-ask question_arrow whats_this left_ptr_help"},
      Shape{"pointer", "hand1 hand2 pointing_hand"},
      Shape{"progress", "left_ptr_watch half-busy"},
      Shape{"wait", "watch"},
      Shape{"cell", "plus"},
      Shape{"crosshair", "cross cross_reverse diamond_cross tcross"},
      Shape{"text", "xterm ibeam"},
      Shape{"vertical-text", ""},
      Shape{"alias", "link dnd-link"},
      Shape{"copy", "dnd-copy"},
      Shape{"move", "all-scroll all-resize fleur size_all"},
      Shape{"no-drop", "dnd-no-drop dnd-none"},
      Shape{"not-allowed", "forbidden crossed_circle circle X_cursor"},
      Shape{"grab", "openhand"},
      Shape{"grabbing", "closedhand dnd-move"},
      Shape{"ew-resize", "e-resize w-resize left_side right_side sb_h_double_arrow h_double_arrow size_hor"},
      Shape{"ns-resize", "n-resize s-resize top_side bottom_side sb_v_double_arrow v_double_arrow size_ver"},
      Shape{"nesw-resize", "ne-resize sw-resize top_right_corner bottom_left_corner fd_double_arrow size_bdiag"},
      Shape{"nwse-resize", "nw-resize se-resize top_left_corner bottom_right_corner bd_double_arrow size_fdiag"},
      Shape{"col-resize", "split_h"},
      Shape{"row-resize", "split_v"},
      Shape{"zoom-in", ""},
      Shape{"zoom-out", ""},
  };

  struct Image {
    int size = 0;
    int width = 0;
    int height = 0;
    int hotX = 0;
    int hotY = 0;
    int delayMs = 0;
    std::vector<std::uint32_t> pixels; // premultiplied ARGB, as Xcursor stores it
  };

  using Handle = std::unique_ptr<RsvgHandle, decltype(&g_object_unref)>;

  Handle parse(const std::string& svg, const fs::path& sheet) {
    GError* error = nullptr;
    RsvgHandle* handle = rsvg_handle_new_from_data(reinterpret_cast<const guint8*>(svg.data()), svg.size(), &error);
    if (handle == nullptr) {
      const std::string why = error != nullptr ? error->message : "not an SVG file";
      g_clear_error(&error);
      throw std::runtime_error(std::format("{}: {}", sheet.string(), why));
    }
    return {handle, &g_object_unref};
  }

  // One cell at a cursor size, without the empty border around the drawing.
  Image
  draw(RsvgHandle* handle, double sheetW, double sheetH, double cellX, double cellY, const std::string& id, int size) {
    const double scale = static_cast<double>(size) / kBaseSize;
    const int side = static_cast<int>(std::ceil(kCell * scale));
    std::vector<std::uint32_t> canvas(static_cast<std::size_t>(side) * side);
    cairo_surface_t* surface = cairo_image_surface_create_for_data(
        reinterpret_cast<unsigned char*>(canvas.data()), CAIRO_FORMAT_ARGB32, side, side, side * 4
    );
    cairo_t* cr = cairo_create(surface);
    cairo_scale(cr, scale, scale);
    cairo_translate(cr, -cellX, -cellY);
    const RsvgRectangle viewport{0, 0, sheetW, sheetH};
    GError* error = nullptr;
    const bool drawn = rsvg_handle_render_layer(handle, cr, ("#" + id).c_str(), &viewport, &error) != FALSE;
    cairo_surface_flush(surface);
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    if (!drawn) {
      const std::string why = error != nullptr ? error->message : "cannot draw";
      g_clear_error(&error);
      throw std::runtime_error(std::format("{}: {}", id, why));
    }

    int left = side;
    int top = side;
    int right = -1;
    int bottom = -1;
    for (int y = 0; y < side; ++y) {
      for (int x = 0; x < side; ++x) {
        if (canvas[static_cast<std::size_t>(y) * side + x] >> 24 != 0) {
          left = std::min(left, x);
          right = std::max(right, x);
          top = std::min(top, y);
          bottom = std::max(bottom, y);
        }
      }
    }
    if (right < 0) {
      throw std::runtime_error(id + ": the cell is empty");
    }
    Image image;
    image.size = size;
    image.width = right - left + 1;
    image.height = bottom - top + 1;
    image.hotX = left;
    image.hotY = top;
    for (int y = top; y <= bottom; ++y) {
      const auto row = canvas.begin() + static_cast<std::ptrdiff_t>(y) * side;
      image.pixels.insert(image.pixels.end(), row + left, row + right + 1);
    }
    return image;
  }

  void put(std::ofstream& out, std::uint32_t value) {
    const std::array<char, 4> bytes{
        static_cast<char>(value), static_cast<char>(value >> 8), static_cast<char>(value >> 16),
        static_cast<char>(value >> 24)
    };
    out.write(bytes.data(), bytes.size());
  }

  void write(const fs::path& path, std::span<const Image> images) {
    std::ofstream out(path, std::ios::binary);
    put(out, 0x72756358); // "Xcur"
    put(out, 16);
    put(out, 0x00010000);
    put(out, static_cast<std::uint32_t>(images.size()));
    auto position = static_cast<std::uint32_t>(16 + 12 * images.size());
    for (const Image& image : images) {
      put(out, kImageType);
      put(out, static_cast<std::uint32_t>(image.size));
      put(out, position);
      position += static_cast<std::uint32_t>(36 + 4 * image.pixels.size());
    }
    for (const Image& image : images) {
      put(out, 36);
      put(out, kImageType);
      put(out, static_cast<std::uint32_t>(image.size));
      put(out, 1);
      for (const int value : {image.width, image.height, image.hotX, image.hotY, image.delayMs}) {
        put(out, static_cast<std::uint32_t>(value));
      }
      for (const std::uint32_t pixel : image.pixels) {
        put(out, pixel);
      }
    }
    if (!out.flush()) {
      throw std::runtime_error("cannot write " + path.string());
    }
  }

  void buildTheme(const fs::path& sheet, const fs::path& outDir) {
    std::ifstream in(sheet, std::ios::binary);
    const std::string svg{std::istreambuf_iterator<char>(in), {}};
    const Handle still = parse(svg, sheet);
    double sheetW = 0;
    double sheetH = 0;
    if (rsvg_handle_get_intrinsic_size_in_pixels(still.get(), &sheetW, &sheetH) == FALSE) {
      throw std::runtime_error(sheet.string() + ": the sheet needs a width and height in px");
    }

    const std::string name = "Andromeda-" + sheet.stem().string();
    const fs::path cursors = outDir / name / "cursors";
    fs::create_directories(cursors);
    std::ofstream(outDir / name / "index.theme")
        << std::format("[Icon Theme]\nName=Andromeda {}\nComment=Andromeda cursors\n", sheet.stem().string());

    for (const Shape& shape : kShapes) {
      const std::string id(shape.name);
      std::smatch cell;
      const std::regex tag(
          "<g id=\"" + id
          + "\" transform=\"translate\\(([\\d.]+) ([\\d.]+)\\)\" data-hotspot=\"([\\d.]+) ([\\d.]+)\""
            "(?: data-spin=\"(\\d+)\" data-centre=\"([\\d.]+) ([\\d.]+)\")?>"
      );
      if (!std::regex_search(svg, cell, tag)) {
        throw std::runtime_error(std::format("{}: no shape {}", sheet.string(), id));
      }
      const double cellX = std::stod(cell[1]);
      const double cellY = std::stod(cell[2]);
      const bool spins = cell[5].matched;

      std::vector<Handle> frames;
      if (spins) {
        const std::string part = "<g id=\"" + id + "-spin\"";
        const std::size_t at = svg.find(part + ">");
        if (at == std::string::npos) {
          throw std::runtime_error(std::format("{}: no {}-spin", sheet.string(), id));
        }
        for (int frame = 0; frame < kSpinFrames; ++frame) {
          std::string turned = svg;
          turned.insert(
              at + part.size(),
              std::format(" transform=\"rotate({} {} {})\"", 360 * frame / kSpinFrames, cell[6].str(), cell[7].str())
          );
          frames.push_back(parse(turned, sheet));
        }
      }

      std::vector<Image> images;
      for (const int size : kSizes) {
        const double scale = static_cast<double>(size) / kBaseSize;
        const std::size_t count = spins ? frames.size() : 1;
        for (std::size_t frame = 0; frame < count; ++frame) {
          Image image = draw(spins ? frames[frame].get() : still.get(), sheetW, sheetH, cellX, cellY, id, size);
          // draw() leaves the crop offset here. The hotspot must lie inside the image.
          image.hotX = std::clamp(static_cast<int>(std::stod(cell[3]) * scale) - image.hotX, 0, image.width - 1);
          image.hotY = std::clamp(static_cast<int>(std::stod(cell[4]) * scale) - image.hotY, 0, image.height - 1);
          image.delayMs = spins ? std::stoi(cell[5]) / kSpinFrames : 0;
          images.push_back(std::move(image));
        }
      }
      write(cursors / id, images);

      for (std::string_view rest = shape.aliases; !rest.empty();) {
        const std::string_view alias = rest.substr(0, rest.find(' '));
        rest.remove_prefix(std::min(rest.size(), alias.size() + 1));
        fs::remove(cursors / alias);
        fs::create_symlink(id, cursors / alias);
      }
    }
  }

} // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "usage: andromeda-build-cursors OUT_DIR SHEET.svg...\n";
    return 2;
  }
  try {
    fs::path outDir = argv[1];
    if (const char* prefix = std::getenv("MESON_INSTALL_DESTDIR_PREFIX"); prefix != nullptr && outDir.is_relative()) {
      outDir = fs::path(prefix) / outDir;
    }
    for (const char* sheet : std::span(argv + 2, static_cast<std::size_t>(argc - 2))) {
      buildTheme(sheet, outDir);
    }
  } catch (const std::exception& error) {
    std::cerr << "andromeda-build-cursors: " << error.what() << '\n';
    return 1;
  }
  return 0;
}
