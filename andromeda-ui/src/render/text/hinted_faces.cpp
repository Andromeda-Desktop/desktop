#include "render/text/hinted_faces.h"

#include <algorithm>
#include <atomic>
#include <cairo-ft.h>
#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include <pango/pangofc-font.h>
#include <sys/stat.h>

#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H
#include FT_OUTLINE_H
#include FT_SIZES_H

namespace {
  constexpr std::size_t kMaxOwnFaces = 12; // about 250 KiB each
  constexpr std::size_t kMaxWarmFaces = 24;
  constexpr std::size_t kMaxUses = 256;
  constexpr std::size_t kMaxFaceSizes = 8;

  // Tells a font file from another one put in its place; all zero for a file that is gone.
  struct FileStamp {
    dev_t device = 0;
    ino_t inode = 0;
    off_t size = 0;
    timespec modified{};
    timespec changed{};

    static FileStamp of(const std::string& path) {
      struct stat info{};
      if (::stat(path.c_str(), &info) != 0) {
        return {};
      }
#ifdef __APPLE__
      return {info.st_dev, info.st_ino, info.st_size, info.st_mtimespec, info.st_ctimespec};
#else
      return {info.st_dev, info.st_ino, info.st_size, info.st_mtim, info.st_ctim};
#endif
    }
    bool operator==(const FileStamp& other) const noexcept {
      const auto same = [](const timespec& a, const timespec& b) {
        return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
      };
      return device == other.device
          && inode == other.inode
          && size == other.size
          && same(modified, other.modified)
          && same(changed, other.changed);
    }
  };

  // Whether Cairo hints this font with FreeType's light autohinter and changes nothing else of its shape.
  bool lightlyHinted(FcPattern* pattern) {
    FcBool hinting = FcTrue;
    FcBool autohint = FcFalse;
    FcBool embolden = FcFalse;
    int style = FC_HINT_FULL;
    FcMatrix* matrix = nullptr;
    FcPatternGetBool(pattern, FC_HINTING, 0, &hinting);
    FcPatternGetBool(pattern, FC_AUTOHINT, 0, &autohint);
    FcPatternGetBool(pattern, FC_EMBOLDEN, 0, &embolden);
    FcPatternGetInteger(pattern, FC_HINT_STYLE, 0, &style);
    const bool slanted = FcPatternGetMatrix(pattern, FC_MATRIX, 0, &matrix) == FcResultMatch
        && (matrix->xx != 1.0 || matrix->yy != 1.0 || matrix->xy != 0.0 || matrix->yx != 0.0);
    return hinting && !autohint && !embolden && !slanted && style == FC_HINT_SLIGHT;
  }
} // namespace

std::uint64_t scaledFontId(cairo_scaled_font_t* font) noexcept {
  static cairo_user_data_key_t kFontIdKey;
  static std::atomic<std::uint64_t> nextId{1};
  if (void* existing = cairo_scaled_font_get_user_data(font, &kFontIdKey); existing != nullptr) {
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(existing));
  }
  const std::uint64_t id = nextId.fetch_add(1, std::memory_order_relaxed);
  cairo_scaled_font_set_user_data(
      font, &kFontIdKey, reinterpret_cast<void*>(static_cast<std::uintptr_t>(id)), nullptr
  );
  return id;
}

struct HintedFaces::Library {
  FT_Library ft = nullptr;
  Library() { FT_Init_FreeType(&ft); }
  ~Library() {
    if (ft != nullptr) {
      FT_Done_FreeType(ft);
    }
  }
  Library(const Library&) = delete;
  Library& operator=(const Library&) = delete;
};

struct HintedFaces::Face {
  FT_Face ft = nullptr;
  struct Size {
    long width = 0;
    long height = 0;
    FT_Size ft = nullptr; // the face owns it
  };
  std::vector<Size> sizes; // the last used at the back
  FileStamp file;
  bool warm = false;
  std::chrono::steady_clock::time_point used;
  Face() = default;
  ~Face() {
    if (ft != nullptr) {
      FT_Done_Face(ft);
    }
  }
  Face(const Face&) = delete;
  Face& operator=(const Face&) = delete;

  bool resize(long width, long height) {
    const auto open = std::ranges::find_if(sizes, [&](const Size& size) {
      return size.width == width && size.height == height;
    });
    if (open != sizes.end()) {
      std::rotate(open, open + 1, sizes.end());
      return FT_Activate_Size(sizes.back().ft) == 0;
    }
    if (sizes.size() >= kMaxFaceSizes) {
      FT_Done_Size(sizes.front().ft);
      sizes.erase(sizes.begin());
    }
    FT_Size size = nullptr;
    if (FT_New_Size(ft, &size) != 0) {
      return false;
    }
    if (FT_Activate_Size(size) != 0 || FT_Set_Char_Size(ft, width, height, 0, 0) != 0) {
      FT_Done_Size(size);
      return false;
    }
    sizes.push_back({.width = width, .height = height, .ft = size});
    return true;
  }
};

HintedFaces& HintedFaces::shared() {
  static HintedFaces faces;
  return faces;
}

HintedFaces::HintedFaces() : m_library(std::make_unique<Library>()) {}
HintedFaces::~HintedFaces() = default;

void HintedFaces::close(Face* face) {
  std::erase_if(m_uses, [face](const auto& use) { return use.second.face == face; });
  std::erase_if(m_faces, [face](const auto& entry) { return entry.second.get() == face; });
}

void HintedFaces::closeUnusedBefore(std::chrono::steady_clock::time_point cutoff) {
  std::vector<Face*> unused;
  for (const auto& [shape, face] : m_faces) {
    if (!face->warm && face->used <= cutoff) {
      unused.push_back(face.get());
    }
  }
  for (Face* face : unused) {
    close(face);
  }
}

void HintedFaces::fontsChanged() {
  m_uses.clear();
  std::erase_if(m_faces, [](const auto& entry) {
    return entry.second->file != FileStamp::of(std::get<0>(entry.first));
  });
}

std::size_t HintedFaces::openSizes() const noexcept {
  std::size_t count = 0;
  for (const auto& [shape, face] : m_faces) {
    count += face->sizes.size();
  }
  return count;
}

void HintedFaces::makeRoom() {
  Face* oldest = nullptr;
  std::size_t own = 0;
  for (const auto& [shape, face] : m_faces) {
    if (face->warm) {
      continue;
    }
    ++own;
    if (oldest == nullptr || face->used < oldest->used) {
      oldest = face.get();
    }
  }
  if (own >= kMaxOwnFaces) {
    close(oldest);
  }
}

HintedFaces::Use HintedFaces::find(PangoFont* font, cairo_scaled_font_t* scaled) {
  if (m_library->ft == nullptr
      || !PANGO_IS_FC_FONT(font)
      || cairo_scaled_font_get_type(scaled) != CAIRO_FONT_TYPE_FT) {
    return {};
  }
  cairo_matrix_t scale;
  cairo_scaled_font_get_scale_matrix(scaled, &scale);
  FcPattern* pattern = nullptr;
  g_object_get(font, "pattern", &pattern, nullptr); // not a reference of ours
  FcChar8* file = nullptr;
  int index = 0;
  if (pattern == nullptr
      || scale.xy != 0.0
      || scale.yx != 0.0
      || scale.xx <= 0.0
      || scale.yy <= 0.0
      || !lightlyHinted(pattern)
      || FcPatternGetString(pattern, FC_FILE, 0, &file) != FcResultMatch) {
    return {};
  }
  FcPatternGetInteger(pattern, FC_INDEX, 0, &index);
  index &= 0xFFFF; // above it: a named instance, whose axes the locked face has

  std::vector<FT_Fixed> axes;
  const FT_Face cairo = cairo_ft_scaled_font_lock_face(scaled);
  if (cairo == nullptr) {
    return {};
  }
  if (FT_MM_Var* variable = nullptr; FT_HAS_MULTIPLE_MASTERS(cairo) && FT_Get_MM_Var(cairo, &variable) == 0) {
    axes.resize(variable->num_axis);
    if (FT_Get_Var_Design_Coordinates(cairo, variable->num_axis, axes.data()) != 0) {
      axes.clear();
    }
    FT_Done_MM_Var(cairo->glyph->library, variable);
  }
  cairo_ft_scaled_font_unlock_face(scaled);
  if (axes.empty()) {
    return {}; // one shape: its tables stay
  }

  const Shape shape{reinterpret_cast<const char*>(file), index, std::vector<long>(axes.begin(), axes.end())};
  auto it = m_faces.find(shape);
  if (it == m_faces.end()) {
    makeRoom();
    auto face = std::make_unique<Face>();
    face->file = FileStamp::of(std::get<0>(shape)); // before the open: a file replaced between them counts as changed
    if (FT_New_Face(m_library->ft, std::get<0>(shape).c_str(), index, &face->ft) != 0
        || FT_Set_Var_Design_Coordinates(face->ft, static_cast<FT_UInt>(axes.size()), axes.data()) != 0) {
      return {};
    }
    it = m_faces.emplace(shape, std::move(face)).first;
  }
  // Cairo rounds the size to 1/64 pixel like this.
  return {
      .face = it->second.get(),
      .width = static_cast<long>(scale.xx * 64.0 + 0.5),
      .height = static_cast<long>(scale.yy * 64.0 + 0.5),
  };
}

HintedFaces::Use HintedFaces::use(PangoFont* font, cairo_scaled_font_t* scaled) {
  const std::uint64_t id = scaledFontId(scaled);
  if (const auto it = m_uses.find(id); it != m_uses.end()) {
    return it->second;
  }
  if (m_uses.size() >= kMaxUses) {
    m_uses.clear();
  }
  const Use found = find(font, scaled);
  m_uses.emplace(id, found);
  return found;
}

std::optional<HintedFaces::Bitmap>
HintedFaces::draw(PangoFont* font, cairo_scaled_font_t* scaled, std::uint32_t glyph, double shift) {
  const Use use = this->use(font, scaled);
  if (use.face == nullptr) {
    return std::nullopt;
  }
  use.face->used = std::chrono::steady_clock::now();
  const FT_Face face = use.face->ft;
  if (!use.face->resize(use.width, use.height)
      || FT_Load_Glyph(face, glyph, FT_LOAD_TARGET_LIGHT | FT_LOAD_NO_BITMAP) != 0
      || face->glyph->format != FT_GLYPH_FORMAT_OUTLINE) {
    return std::nullopt;
  }
  FT_Outline_Translate(&face->glyph->outline, static_cast<FT_Pos>(shift * 64.0), 0);
  if (FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL) != 0) {
    return std::nullopt;
  }
  const FT_Bitmap& bitmap = face->glyph->bitmap;
  return Bitmap{
      .left = face->glyph->bitmap_left,
      .top = -face->glyph->bitmap_top,
      .width = static_cast<int>(bitmap.width),
      .height = static_cast<int>(bitmap.rows),
      .pitch = bitmap.pitch,
      .pixels = bitmap.buffer,
  };
}

void HintedFaces::warm(PangoFont* font, cairo_scaled_font_t* scaled) {
  const auto warm = std::ranges::count_if(m_faces, [](const auto& entry) { return entry.second->warm; });
  if (static_cast<std::size_t>(warm) >= kMaxWarmFaces) {
    return;
  }
  const Use use = this->use(font, scaled);
  if (use.face != nullptr && use.face->resize(use.width, use.height)) {
    use.face->warm = true;
    FT_Load_Glyph(use.face->ft, FT_Get_Char_Index(use.face->ft, 'a'), FT_LOAD_TARGET_LIGHT | FT_LOAD_NO_BITMAP);
  }
}
