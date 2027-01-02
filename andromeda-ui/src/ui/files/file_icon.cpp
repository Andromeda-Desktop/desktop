#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "ui/files/file_icon.h"
#include "core/blocking_pool.h"
#include "core/sys/sys.h"

#include "core/deferred_call.h"
#include "core/files/file_info.h"
#include "core/files/resource_paths.h"
#include "core/log.h"
#include "render/core/color.h"
#include "render/core/image_file_loader.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/core/thumbnail_service.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/bounded_cache.h"

#include <algorithm>
#include <unistd.h>
#include <sys/stat.h>
#include <optional>
#include <fstream>
#include <format>
#include <cstdlib>
#include <array>
#include <cmath>
#include <utility>
#include <condition_variable>
#include <deque>
#include <dirent.h>
#include <glib.h>
#include <map>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

// One uploaded picture, shared by the cache and every icon that shows it, so eviction never frees one on screen.
struct FileArt {
  TextureHandle handle;
  float side = 0.0F;                  // pages: logical px of the square covered from the icon's top left corner
  TextureManager* textures = nullptr; // null: nothing to unload

  FileArt() = default;
  FileArt(const FileArt&) = delete;
  FileArt& operator=(const FileArt&) = delete;
  ~FileArt() {
    if (textures != nullptr) {
      textures->unload(handle);
    }
  }
};

namespace {
  // The art is drawn on a 64 grid (mockup .fold / .pg); every offset below is in those units.
  constexpr float kGrid = 64.0F;
  // Art geometry in 64-grid units, scaled to the icon size.
  constexpr float grid(int units, float u) { return static_cast<float>(units) * u; }

  // The drawn page per kind (mockup .pg variants): text lines, a PDF with a chart, a spreadsheet grid, a slide card,
  // a zip with its zipper, a video with no frame yet.
  enum class Art : std::uint8_t { Doc, Text, Pdf, Sheet, Slide, Zip, Video };
  struct Kind {
    const char* badge;   // "" = no badge
    std::uint32_t color; // badge colour
    Art art = Art::Doc;
  };

  std::string extensionOf(const std::string& name) {
    const std::size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot == 0) {
      return {};
    }
    std::string ext = name.substr(dot + 1);
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
  }

  Kind pageKind(const FileInfo& info) {
    const std::string ext = extensionOf(info.displayName());
    static const std::map<std::string, Kind> kKinds{
        {"pdf", {"PDF", 0xd93025, Art::Pdf}},     {"ods", {"ODS", 0x1a7f37, Art::Sheet}},
        {"xlsx", {"XLSX", 0x1a7f37, Art::Sheet}}, {"csv", {"CSV", 0x1a7f37, Art::Sheet}},
        {"odp", {"ODP", 0xe0457b, Art::Slide}},   {"pptx", {"PPTX", 0xe0457b, Art::Slide}},
        {"key", {"KEY", 0xe0457b, Art::Slide}},   {"doc", {"DOC", 0x2a6fd8}},
        {"docx", {"DOCX", 0x2a6fd8}},             {"odt", {"ODT", 0x2a6fd8}},
        {"rtf", {"RTF", 0x2a6fd8}},               {"md", {"MD", 0x5b5b66, Art::Text}},
        {"txt", {"TXT", 0x5b5b66, Art::Text}},    {"json", {"JSON", 0x5b5b66, Art::Text}},
        {"zip", {"ZIP", 0xb45309, Art::Zip}},     {"7z", {"7Z", 0xb45309, Art::Zip}},
        {"tar", {"TAR", 0xb45309, Art::Zip}},     {"gz", {"GZ", 0xb45309, Art::Zip}},
        {"xz", {"XZ", 0xb45309, Art::Zip}},       {"zst", {"ZST", 0xb45309, Art::Zip}},
        {"rar", {"RAR", 0xb45309, Art::Zip}},     {"iso", {"ISO", 0x6b7280}},
        {"cpp", {"C++", 0x5147e5, Art::Text}},    {"h", {"H", 0x5147e5, Art::Text}},
        {"rs", {"RS", 0xb7410e, Art::Text}},      {"py", {"PY", 0x3776ab, Art::Text}},
        {"sh", {"SH", 0x1a7f37, Art::Text}},      {"html", {"HTML", 0xe34c26, Art::Text}},
    };
    if (auto it = kKinds.find(ext); it != kKinds.end()) {
      return it->second;
    }
    return {"", 0x5b5b66, Art::Doc};
  }

  // A user folder's emblem (mockup place()): XDG dirs and home.
  const char* emblemFor(const fs::path& path) {
    static const std::array<std::pair<GUserDirectory, const char*>, 6> kDirs{{
        {G_USER_DIRECTORY_DESKTOP, "desktop"},     {G_USER_DIRECTORY_DOCUMENTS, "documents"},
        {G_USER_DIRECTORY_DOWNLOAD, "downloads"},  {G_USER_DIRECTORY_PICTURES, "pictures"},
        {G_USER_DIRECTORY_MUSIC, "music"},         {G_USER_DIRECTORY_VIDEOS, "videos"},
    }};
    const fs::path home = g_get_home_dir();
    for (const auto& [dir, emblem] : kDirs) {
      const char* p = g_get_user_special_dir(dir);
      if (p != nullptr && fs::path(p) != home && fs::path(p) == path) {
        return emblem;
      }
    }
    return nullptr;
  }

  // Rasterised icons on disk, so a start parses no SVG: <cache>/andromeda/files-icons/<asset>-<px>.rgba holds this
  // header and the RGBA rows; valid while the SVG's mtime and size match.
  struct IconRasterHeader {
    std::array<char, 8> magic{'A', 'N', 'D', 'I', 'C', 'O', 'N', '1'};
    std::int64_t mtimeNs = 0;
    std::int64_t size = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    bool operator==(const IconRasterHeader&) const = default;
  };

  fs::path iconRasterPath(const std::string& asset, int px) {
    const std::string cache = xdg::cacheHome();
    const fs::path root = cache.empty() ? fs::path("/tmp/.cache") : fs::path(cache);
    std::string name = asset;
    std::ranges::replace(name, '/', '_');
    return root / "andromeda" / "files-icons" / std::format("{}-{}.rgba", name, px);
  }

  std::optional<LoadedImageFile> readIconRaster(const fs::path& file, const IconRasterHeader& source) {
    std::ifstream in(file, std::ios::binary);
    IconRasterHeader header;
    if (!in.read(reinterpret_cast<char*>(&header), sizeof header)) {
      return std::nullopt;
    }
    IconRasterHeader expected = source;
    expected.width = header.width;
    expected.height = header.height;
    if (header != expected || header.width <= 0 || header.height <= 0 || header.width > 4096 || header.height > 4096) {
      return std::nullopt;
    }
    LoadedImageFile image{.rgba = std::vector<std::uint8_t>(static_cast<std::size_t>(header.width) * header.height * 4),
                          .width = header.width, .height = header.height};
    if (!in.read(reinterpret_cast<char*>(image.rgba.data()), static_cast<std::streamsize>(image.rgba.size()))) {
      return std::nullopt;
    }
    return image;
  }

  void writeIconRaster(const fs::path& file, IconRasterHeader header, const LoadedImageFile& image) {
    header.width = image.width;
    header.height = image.height;
    std::string bytes(reinterpret_cast<const char*>(&header), sizeof header);
    bytes.append(reinterpret_cast<const char*>(image.rgba.data()), image.rgba.size());
    andromeda::writeFileAsync(file, std::move(bytes));
  }

  TextureHandle uploadIcon(TextureManager& tm, const LoadedImageFile& image) {
    TextureHandle handle = tm.loadFromRgba(image.rgba.data(), image.width, image.height);
    bool opaque = true;
    for (std::size_t i = 3; i < image.rgba.size(); i += 4) {
      if (image.rgba[i] != 0xFF) {
        opaque = false;
        break;
      }
    }
    handle.opaque = handle.valid() && opaque;
    return handle;
  }

  // A plain asset has a name and a size; a drawn page adds its colour, art, scale and text generation.
  struct ArtKey {
    std::string name;
    float size = 0.0F;
    std::uint32_t color = 0;
    Art art = Art::Doc;
    float scale = 1.0F;
    std::uint64_t textGeneration = 0;
    bool operator==(const ArtKey&) const = default;
  };
  struct ArtKeyHash {
    std::size_t operator()(const ArtKey& key) const noexcept {
      std::size_t seed = std::hash<std::string>{}(key.name);
      for (const std::size_t part :
           {std::hash<float>{}(key.size), std::hash<std::uint32_t>{}(key.color),
            static_cast<std::size_t>(key.art), std::hash<float>{}(key.scale),
            std::hash<std::uint64_t>{}(key.textGeneration)}) {
        seed ^= part + 0x9e3779b9U + (seed << 6U) + (seed >> 2U);
      }
      return seed;
    }
  };

  // Never destroyed: at exit the GL context that owns the textures is already gone.
  class ArtCache {
  public:
    using Entries = BoundedCache<ArtKey, std::shared_ptr<FileArt>, ArtKeyHash>;

    ArtCache(CacheName name, std::size_t bytes)
        : m_entries(
              name, {.entries = 512, .bytes = bytes},
              [](const std::shared_ptr<FileArt>& art) {
                return static_cast<std::size_t>(art->handle.width) * static_cast<std::size_t>(art->handle.height) * 4U;
              },
              {}, CacheRelease::UnderPressure
          ) {}

    // A new GL context (compositor reconnect) has a new generation: the cached handles name dead textures.
    Entries& of(const TextureManager& textures) {
      if (textures.generation() != m_generation) {
        m_entries.clear([](ArtKey&, std::shared_ptr<FileArt>& art) { art->textures = nullptr; });
        m_generation = textures.generation();
      }
      return m_entries;
    }

  private:
    Entries m_entries;
    std::uint64_t m_generation = 0;
  };

  std::shared_ptr<FileArt> uploadArt(TextureManager& tm, const LoadedImageFile& image, float side = 0.0F) {
    auto art = std::make_shared<FileArt>();
    art->handle = uploadIcon(tm, image);
    art->side = side;
    art->textures = &tm;
    return art;
  }

  // One texture per (asset, pixel size) for every icon on screen: SVG rasterising stays off the scroll path.
  std::shared_ptr<FileArt> iconTexture(Renderer& renderer, const std::string& asset, int px) {
    // A view's art cannot cover more than two layers of a 3840x2160 screen (a folder is two): 64 MiB.
    static auto* cache = new ArtCache("files.icons", 64U * 1024U * 1024U);
    TextureManager* tm = &renderer.textureManager();
    ArtCache::Entries& entries = cache->of(*tm);
    const ArtKey key{.name = asset, .size = static_cast<float>(px)};
    if (const auto* hit = entries.find(key)) {
      return *hit;
    }
    const fs::path svg = asset.starts_with('/') ? fs::path(asset) : fs::path(paths::assetPath("files-icons/" + asset + ".svg"));
    struct stat st{};
    if (::stat(svg.c_str(), &st) != 0) {
      return entries.put(key, std::make_shared<FileArt>());
    }
    const IconRasterHeader source{.mtimeNs = sys::mtimeNs(st),
                                  .size = static_cast<std::int64_t>(st.st_size)};
    const fs::path raster = iconRasterPath(asset, px);
    std::optional<LoadedImageFile> image = readIconRaster(raster, source);
    if (!image.has_value()) {
      auto loaded = loadImageFile(svg.string(), px);
      if (!loaded) {
        static constexpr Logger kLog("file-icon");
        kLog.warn("failed to load icon {}: {}", svg.string(), loaded.error());
        return entries.put(key, std::make_shared<FileArt>());
      }
      image = std::move(*loaded);
      writeIconRaster(raster, source, *image);
    }
    return entries.put(key, uploadArt(*tm, *image));
  }

  // mockup .play: a circle with a triangle of 2/5 its size.
  Box* addPlayCircle(Node& parent, float d, std::uint32_t rgba) {
    Box* circle = static_cast<Box*>(parent.addChild(ui::box({})));
    circle->setSize(d, d);
    circle->setRadius(d / 2.0F);
    circle->setFill(rgbaHex(rgba));
    auto* glyph = static_cast<Glyph*>(circle->addChild(std::make_unique<Glyph>()));
    const float g = d * 0.4F;
    glyph->setGlyph("media-play");
    glyph->setColor(rgbHex(0xffffff));
    glyph->setGlyphSize(g);
    glyph->setSize(g, g);
    glyph->setPosition(std::round((d - g) / 2.0F), std::round((d - g) / 2.0F));
    return circle;
  }

  // The dark card of a video with no frame yet: its top edge and height in an icon of `size`.
  std::pair<float, float> videoCard(float size) {
    const float u = size / kGrid;
    const float h = grid(40, u);
    return {std::round(size - h - grid(2, u)), h};
  }

  // The drawn page or card of `kind` in an icon of `size`.
  std::unique_ptr<Node> pageArt(Renderer& renderer, const Kind& kind, float size) {
    const float u = size / kGrid;
    const bool small = size < kGrid / 2.0F;
    auto root = std::make_unique<Node>();
    Box* page = static_cast<Box*>(root->addChild(ui::box({})));
    page->setRadius(grid(4, u));
    page->setBorder(rgbaHex(0x00000033), 0.5F * u);
    const auto place = [&](float x, float y, float w, float h, std::uint32_t rgb, float radius = 0.0F) {
      Box* b = static_cast<Box*>(page->addChild(ui::box({})));
      b->setPosition(x * u, y * u);
      b->setSize(w * u, h * u);
      b->setRadius(radius * u);
      b->setFill(rgbHex(rgb));
      return b;
    };

    if (kind.art == Art::Video) {
      // mockup .thumb: a dark 64 x 40 card, r 4, hairline, the play circle in its middle.
      const auto [top, h] = videoCard(size);
      page->setPosition(0.0F, top);
      page->setSize(size, h);
      page->setFill(rgbHex(0x2b2f3a));
      const float d = grid(20, u);
      addPlayCircle(*root, d, 0xffffff40)->setPosition(std::round((size - d) / 2.0F), std::round(top + (h - d) / 2.0F));
      return root;
    }
    if (kind.art == Art::Slide) {
      // mockup .slide: a 64 x 40 card (the pink to orange wash as its middle colour), two white title bars.
      page->setPosition(0.0F, std::round(size - grid(52, u)));
      page->setSize(size, grid(40, u));
      page->setFill(rgbHex(0xef725f));
      if (!small) {
        place(6, 6, 31, 4, 0xffffff, 2);
        place(6, 14, 21, 2, 0xf8d4cc, 1);
      }
      return root;
    }

    // mockup .pg: a 48 x 60 page, hairline, badge bottom left.
    const float w = 48.0F;
    const float h = 60.0F;
    page->setPosition(std::round((size - w * u) / 2.0F), std::round(size - h * u - 2.0F * u));
    page->setSize(w * u, h * u);
    page->setFill(rgbHex(kind.art == Art::Zip ? 0xefc88a : 0xffffff));
    if (small) {
      // mockup list rows (20 px): three grey lines and a band in the kind colour along the bottom.
      for (int i = 0; i < 3; ++i) {
        place(10, 12.0F + 10.0F * static_cast<float>(i), i == 2 ? 20 : 28, 4, 0x9a9faa, 2);
      }
      place(0, h - 12, w, 12, kind.color)->setRadii(Radii(0.0F, 0.0F, grid(4, u), grid(4, u)));
      return root;
    }
    switch (kind.art) {
    case Art::Sheet: {
      // .pg.xls: a green header row over a 4 x 7 grid of 6 px cells with hairlines.
      place(0, 0, w, 6, 0x1a7f37)->setRadii(Radii(grid(4, u), grid(4, u), 0.0F, 0.0F));
      for (int i = 0; i < 3; ++i) {
        place(12.0F * static_cast<float>(i + 1), 6, 0.5F, 42, 0xd5dae2);
      }
      for (int i = 0; i < 8; ++i) {
        place(0, 6.0F * static_cast<float>(i + 2) - 0.5F, w, 0.5F, 0xd5dae2);
      }
      break;
    }
    case Art::Zip: {
      // A zipper down the middle: a tan strip with dark teeth every 4 px.
      place(21, 6, 6, 40, 0xc99b55);
      for (int i = 0; i < 10; ++i) {
        place(21, 6.0F + 4.0F * static_cast<float>(i), 6, 2, 0x7a5a2a);
      }
      break;
    }
    default: {
      // Header bar, then 2 px lines on a 4 px pitch; a PDF stops after 3 lines for its chart.
      place(6, 6, kind.art == Art::Text ? 18 : 25, 4, 0x3a3f4b, 1);
      const int lines = kind.art == Art::Pdf ? 3 : 9;
      for (int i = 0; i < lines; ++i) {
        static constexpr std::array<float, 8> kWidths{36, 32, 34, 25, 31, 22, 32, 27}; // mockup lines() 100 90 95 70 %
        place(
            6, 14.0F + 4.0F * static_cast<float>(i), kWidths[static_cast<std::size_t>(i) % kWidths.size()], 2, 0xc3c8d2,
            1
        );
      }
      if (kind.art == Art::Pdf) {
        const std::array<float, 4> bars{5, 9, 7, 12};
        for (std::size_t i = 0; i < bars.size(); ++i) {
          place(6.0F + 6.0F * static_cast<float>(i), 40.0F - bars[i], 4, bars[i], 0x5147e5, 1);
        }
      }
      break;
    }
    }
    if (kind.badge[0] != '\0') {
      Box* badge = static_cast<Box*>(page->addChild(ui::box({})));
      auto* text = static_cast<Label*>(badge->addChild(ui::label({.fontWeight = FontWeight::Bold, .maxLines = 1})));
      text->setText(kind.badge);
      text->setFontSize(grid(8, u));
      text->setColor(rgbHex(0xffffff));
      text->layout(renderer);
      const float bh = 12.0F * u;
      badge->setSize(text->width() + Tokens::spaceP8 * u, bh);
      badge->setPosition(4.0F * u, h * u - bh - 4.0F * u);
      badge->setRadius(grid(2, u));
      badge->setFill(rgbHex(kind.color));
      text->setPosition(4.0F * u, (bh - text->height()) / 2.0F);
    }
    return root;
  }

  // The page or card as one texture for every icon that shows it: a file cell draws one picture, not twenty shapes.
  std::shared_ptr<FileArt> pageTexture(Renderer& renderer, const Kind& kind, float size) {
    // A page is one layer over its icon, so a view's pages cannot cover more than a 3840x2160 screen: 32 MiB.
    static auto* cache = new ArtCache("files.pages", 32U * 1024U * 1024U);
    TextureManager& tm = renderer.textureManager();
    ArtCache::Entries& entries = cache->of(tm);
    const float scale = renderer.renderScale();
    ArtKey key{
        .name = kind.badge,
        .size = size,
        .color = kind.color,
        .art = kind.art,
        .scale = scale,
        .textGeneration = renderer.textMetricsGeneration()
    };
    if (const auto* hit = entries.find(key)) {
      return *hit;
    }
    // The first whole logical size that is also a whole number of pixels, so the copy lands 1:1 on the screen.
    const int least = static_cast<int>(std::ceil(size));
    int side = least;
    for (int s = least; s < least + 12; ++s) {
      const float px = static_cast<float>(s) * scale;
      if (std::abs(px - std::round(px)) < 0.01F) {
        side = s;
        break;
      }
    }
    const std::unique_ptr<Node> art = pageArt(renderer, kind, size);
    const std::optional<LoadedImageFile> image = renderer.renderToImage(*art, side, side);
    if (!image) {
      return std::make_shared<FileArt>();
    }
    return entries.put(std::move(key), uploadArt(tm, *image, static_cast<float>(side)));
  }

  // Folder peeks: up to 3 visible entries per folder, read on a worker, cached by path + mtime.
  struct PeekItem {
    FileIcon::Peek kind;
    std::string name;
  };
  struct PeekEntry {
    std::int64_t mtimeNs = 0;
    std::vector<PeekItem> peeks; // empty until the read lands
  };
  // Main thread only. Kept while nothing shows a folder: a dropped one shows empty until it is read again.
  BoundedCache<std::string, PeekEntry>& peekCache() {
    static BoundedCache<std::string, PeekEntry> cache{
        "files.folder-peeks", {.entries = 4096, .bytes = 1024 * 1024},
        [](const PeekEntry& entry) {
          std::size_t bytes = sizeof entry;
          for (const PeekItem& item : entry.peeks) {
            bytes += sizeof item + item.name.size();
          }
          return bytes;
        }
    };
    return cache;
  }
  std::map<int, std::function<void()>> g_peekListeners;
  int g_nextPeekListener = 1;

  // One worker reads every folder peek in order: a fast scroll through 1000 folders queues work, not 1000 threads.
  void enqueuePeek(std::function<void()> job) {
    struct Queue {
      std::mutex mutex;
      std::condition_variable wake;
      std::deque<std::function<void()>> jobs;
      bool started = false;
    };
    // Never destroyed: the detached worker waits on it until the process ends, and a condition_variable destroyed
    // at exit while a thread waits on it blocks exit() forever (pthread_cond_destroy).
    static auto* q = new Queue;
    std::scoped_lock lock(q->mutex);
    q->jobs.push_back(std::move(job));
    if (!q->started) {
      q->started = true;
      BlockingPool::instance().run([] {
        while (true) {
          std::function<void()> next;
          {
            std::unique_lock wait(q->mutex);
            q->wake.wait(wait, [] { return !q->jobs.empty(); });
            next = std::move(q->jobs.front());
            q->jobs.pop_front();
          }
          next();
        }
      });
    }
    q->wake.notify_one();
  }

  FileIcon::Peek peekKind(const std::string& name) {
    const std::string ext = extensionOf(name);
    if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "webp" || ext == "heic" || ext == "gif" || ext == "mov"
        || ext == "mp4" || ext == "mkv" || ext == "avif" || ext == "jxl") {
      return FileIcon::Peek::Image;
    }
    if (ext == "ods" || ext == "xlsx" || ext == "csv") {
      return FileIcon::Peek::Sheet;
    }
    return ext == "pdf" ? FileIcon::Peek::Pdf : FileIcon::Peek::Page;
  }

  std::vector<PeekItem> peekFolder(const std::string& path, std::int64_t mtimeNs) {
    if (const PeekEntry* entry = peekCache().find(path); entry != nullptr && entry->mtimeNs == mtimeNs) {
      return entry->peeks;
    }
    peekCache().put(path, PeekEntry{.mtimeNs = mtimeNs});
    enqueuePeek([path, mtimeNs] {
      std::vector<PeekItem> peeks;
      if (DIR* dir = ::opendir(path.c_str())) {
        // Bounded: a huge or slow folder costs at most this many records.
        constexpr int kScanLimit = 64;
        int scanned = 0;
        while (const dirent* e = ::readdir(dir)) {
          if (++scanned > kScanLimit || peeks.size() == 3) {
            break;
          }
          if (e->d_name[0] == '.' || e->d_type == DT_DIR) {
            continue;
          }
          peeks.push_back({peekKind(e->d_name), e->d_name});
        }
        ::closedir(dir);
      }
      if (peeks.empty()) {
        return;
      }
      DeferredCall::callLater([path, mtimeNs, peeks = std::move(peeks)] {
        PeekEntry* entry = peekCache().find(path);
        if (entry == nullptr || entry->mtimeNs != mtimeNs) {
          return;
        }
        entry->peeks = peeks;
        peekCache().remeasure(path);
        // One rebind per loop turn for every peek that landed in it, not one per folder.
        static bool posted = false;
        if (!std::exchange(posted, true)) {
          DeferredCall::callLater([] {
            posted = false;
            const auto listeners = g_peekListeners;
            for (const auto& [id, fn] : listeners) {
              fn();
            }
          });
        }
      });
    });
    return {};
  }
} // namespace

int FileIcon::addPeekListener(std::function<void()> changed) {
  const int id = g_nextPeekListener++;
  g_peekListeners.emplace(id, std::move(changed));
  return id;
}

void FileIcon::removePeekListener(int id) { g_peekListeners.erase(id); }

FileIcon::FileIcon(float size) : m_size(size) {
  m_back = static_cast<Image*>(addChild(std::make_unique<Image>()));
  m_thumb = static_cast<Image*>(addChild(std::make_unique<Image>()));
  setSize(size, size);
}

void FileIcon::buildFolder() {
  if (m_front != nullptr) {
    return;
  }
  // Over the folder rear, under nothing else a folder shows.
  std::size_t at = 1;
  for (int i = 0; i < 3; ++i) {
    Box* mini = static_cast<Box*>(insertChildAt(at++, ui::box({})));
    m_minis.push_back(mini);
    std::array<Box*, 6> lines{};
    for (Box*& line : lines) {
      line = static_cast<Box*>(mini->addChild(ui::box({})));
    }
    m_miniLines.push_back(lines);
    m_miniThumbs[static_cast<std::size_t>(i)] = static_cast<Image*>(mini->addChild(std::make_unique<Image>()));
    m_miniThumbs[static_cast<std::size_t>(i)]->setFit(ImageFit::Cover);
  }
  m_front = static_cast<Image*>(insertChildAt(at++, std::make_unique<Image>()));
  m_emblem = static_cast<Image*>(insertChildAt(at, std::make_unique<Image>()));
}

FileIcon::~FileIcon() {
  releaseThumb();
  releaseMiniThumbs();
}

void FileIcon::releaseMiniThumbs() {
  for (std::string& path : m_miniThumbPaths) {
    if (m_thumbs != nullptr && !path.empty()) {
      m_thumbs->release(path, m_miniThumbPx);
    }
    path.clear();
  }
}

void FileIcon::releaseThumb() {
  if (m_thumbs != nullptr && !m_thumbPath.empty()) {
    m_thumbs->release(m_thumbPath, m_thumbPx);
  }
  m_thumbPath.clear();
}

bool FileIcon::bindThumb(Renderer& renderer, const fs::path& path, ThumbnailService* thumbnails, bool video) {
  if (thumbnails == nullptr) {
    return false;
  }
  const std::string key = path.string();
  const int px = static_cast<int>(std::ceil(m_size * renderer.renderScale()));
  if (key != m_thumbPath || thumbnails != m_thumbs || px != m_thumbPx) {
    releaseThumb();
    m_thumbs = thumbnails;
    m_thumbPath = key;
    m_thumbPx = px;
    (void)thumbnails->acquire(key, px);
  }
  const TextureHandle handle = thumbnails->peek(key, px);
  if (handle.id == 0 || handle.width <= 0 || handle.height <= 0) {
    return false;
  }
  // mockup .thumb: the picture at its own aspect inside a 64 x 52 box (a square photo no heavier than its
  // neighbours), r 4, hairline.
  const float u = m_size / kGrid;
  const float boxH = grid(52, u);
  const float aspect = static_cast<float>(handle.width) / static_cast<float>(handle.height);
  float w = m_size;
  float h = std::round(m_size / aspect);
  if (h > boxH) {
    h = boxH;
    w = std::round(boxH * aspect);
  }
  m_thumb->setExternalTexture(renderer, handle);
  m_thumb->setSize(w, h);
  m_thumb->setPosition(std::round((m_size - w) / 2.0F), std::round(m_size - h - grid(2, u)));
  m_thumb->setRadius(grid(4, u));
  m_thumb->setBorder(rgbaHex(0x00000033), grid(1, u) / 2.0F);
  m_thumb->setVisible(true);
  if (video) {
    const float d = grid(20, u);
    if (m_play == nullptr) {
      m_play = addPlayCircle(*this, d, 0x00000080);
    }
    m_play->setPosition(std::round((m_size - d) / 2.0F), std::round(m_size - h / 2.0F - d / 2.0F - grid(2, u)));
    m_play->setVisible(true);
  }
  return true;
}

void FileIcon::hideAll() {
  for (Node* n : std::initializer_list<Node*>{m_back, m_front, m_emblem, m_thumb, m_play, m_duration}) {
    if (n != nullptr) {
      n->setVisible(false);
    }
  }
  for (Box* b : m_minis) {
    b->setVisible(false);
  }
}

void FileIcon::doLayout(Renderer& renderer) {
  if (m_boundInfo.has_value() && renderer.renderScale() != m_boundScale) {
    const FileInfo info = *m_boundInfo;
    bind(renderer, info, m_boundPath, m_boundThumbs, m_boundDuration);
  }
  Node::doLayout(renderer);
}

void FileIcon::bind(Renderer& renderer, const FileInfo& info, const fs::path& path, ThumbnailService* thumbnails,
                    std::string_view duration) {
  m_boundInfo = info;
  m_boundDuration = duration;
  m_boundPath = path;
  m_boundThumbs = thumbnails;
  m_boundScale = renderer.renderScale();
  setSize(m_size, m_size);
  hideAll();
  if (info.isDir) {
    releaseThumb();
    m_thumbs = thumbnails;
    bindFolder(renderer, path, info.mtimeNs);
    return;
  }
  releaseMiniThumbs();
  const std::string& type = info.contentType;
  const bool image = type.starts_with("image/");
  const bool video = type.starts_with("video/");
  if ((image || video || type == "application/pdf") && bindThumb(renderer, path, thumbnails, video)) {
    if (video) {
      showDuration(renderer, m_thumb->x() + m_thumb->width(), m_thumb->y() + m_thumb->height());
    }
    return;
  }
  if (!image && !video && type != "application/pdf") {
    releaseThumb();
  }
  if (image) {
    bindArt(renderer, "pictures", 0.875F);
  } else if (video) {
    std::shared_ptr<FileArt> card = pageTexture(renderer, {"", 0, Art::Video}, m_size);
    const float side = card->side;
    showBack(renderer, std::move(card), side, 0.0F);
    const auto [top, height] = videoCard(m_size);
    showDuration(renderer, m_size, top + height);
  } else if (type.starts_with("audio/")) {
    bindArt(renderer, "music", 0.875F);
  } else {
    std::shared_ptr<FileArt> page = pageTexture(renderer, pageKind(info), m_size);
    const float side = page->side;
    showBack(renderer, std::move(page), side, 0.0F);
  }
}

void FileIcon::bindArt(Renderer& renderer, const char* asset, float fraction) {
  const float side = std::round(m_size * fraction);
  const int px = static_cast<int>(std::ceil(side * renderer.renderScale()));
  showBack(renderer, iconTexture(renderer, asset, px), side, std::round((m_size - side) / 2.0F));
}

void FileIcon::showBack(Renderer& renderer, std::shared_ptr<FileArt> art, float side, float offset) {
  m_back->setExternalTexture(renderer, art->handle);
  m_backArt = std::move(art);
  m_back->setSize(side, side);
  m_back->setPosition(offset, offset);
  m_back->setVisible(true);
}

void FileIcon::showDuration(Renderer& renderer, float right, float bottom) {
  // mockup .dur: 600 8/12 white on black 55 %, padding 0 2, r 2, 2 in from the picture's lower right corner.
  const float u = m_size / kGrid;
  if (m_boundDuration.empty() || m_size < kGrid / 2.0F) {
    return;
  }
  if (m_duration == nullptr) {
    m_duration = static_cast<Box*>(addChild(ui::box({})));
    m_durationText =
        static_cast<Label*>(m_duration->addChild(ui::label({.fontWeight = FontWeight::SemiBold, .maxLines = 1})));
    m_durationText->setColor(rgbHex(0xffffff));
  }
  m_durationText->setText(m_boundDuration);
  m_durationText->setFontSize(grid(8, u));
  m_durationText->layout(renderer);
  const float h = grid(12, u);
  const float w = std::round(m_durationText->width() + 4.0F * u);
  m_duration->setSize(w, h);
  m_duration->setRadius(grid(2, u));
  m_duration->setFill(rgbaHex(0x0000008c));
  m_duration->setPosition(std::round(right - w - 2.0F * u), std::round(bottom - h - 2.0F * u));
  m_durationText->setPosition(std::round(2.0F * u), std::round((h - m_durationText->height()) / 2.0F));
  m_duration->setVisible(true);
}

void FileIcon::bindFolder(Renderer& renderer, const fs::path& path, std::int64_t mtimeNs) {
  const float u = m_size / kGrid;
  const int px = static_cast<int>(std::ceil(m_size * renderer.renderScale()));
  const char* emblem = emblemFor(path);
  if (emblem != nullptr && m_size < kGrid / 2.0F) {
    // List and column rows (mockup §2-3): the place art alone, as in the sidebar.
    showBack(renderer, iconTexture(renderer, emblem, px), m_size, 0.0F);
    return;
  }
  buildFolder();
  if (emblem != nullptr) {
    // place(): the plain folder and its emblem at the lower right (mockup .place).
    showBack(renderer, iconTexture(renderer, "folder", px), m_size, 0.0F);
    const float e = std::round(m_size / 2.0F);
    std::shared_ptr<FileArt> art = iconTexture(renderer, emblem, static_cast<int>(std::ceil(e * renderer.renderScale())));
    m_emblem->setExternalTexture(renderer, art->handle);
    m_emblemArt = std::move(art);
    m_emblem->setSize(e, e);
    m_emblem->setPosition(m_size - e, m_size - e - std::round(4.0F * u));
    m_emblem->setVisible(true);
    return;
  }
  showBack(renderer, iconTexture(renderer, "folder-back", px), m_size, 0.0F);
  // Contents ride inside: the rear item highest, only their tops show above the front flap (mockup fold()). DESIGN
  // "Files v2 icons and previews": 3 from 64 px up, 1 at 48, none below (small tiles are unreadable).
  const std::size_t most = m_size >= kGrid ? 3 : m_size >= 48.0F ? 1 : 0;
  const auto peeks = most > 0 ? peekFolder(path.string(), mtimeNs) : std::vector<PeekItem>{};
  static constexpr std::array<std::array<std::array<float, 3>, 3>, 4> kPos{{
      {},
      {{{10, 12, 0}}},
      {{{14, 10, 4}, {8, 14, -3}}},
      {{{14, 6, 5}, {6, 10, -4}, {10, 14, 0}}},
  }};
  const std::size_t n = std::min(peeks.size(), most);
  const int thumbPx = static_cast<int>(std::ceil(44.0F * u * renderer.renderScale()));
  std::array<std::string, 3> wanted;
  for (std::size_t i = 0; i < n; ++i) {
    if (peeks[i].kind == Peek::Image && m_thumbs != nullptr) {
      wanted[i] = (path / peeks[i].name).string();
    }
  }
  if (wanted != m_miniThumbPaths || thumbPx != m_miniThumbPx) {
    releaseMiniThumbs();
    m_miniThumbPx = thumbPx;
    for (std::size_t i = 0; i < wanted.size(); ++i) {
      if (!wanted[i].empty()) {
        (void)m_thumbs->acquire(wanted[i], thumbPx);
      }
    }
    m_miniThumbPaths = wanted;
  }
  for (std::size_t i = 0; i < n; ++i) {
    Box* mini = m_minis[i];
    const bool image = peeks[i].kind == Peek::Image;
    const float w = (image ? 44.0F : 36.0F) * u;
    const float h = (image ? 32.0F : 44.0F) * u;
    const auto& [x, y, deg] = kPos[n][i];
    mini->setPosition(std::round((x + (image ? 0.0F : 4.0F)) * u), std::round(y * u));
    mini->setSize(w, h);
    mini->setRadius(grid(3, u));
    mini->setFill(image ? rgbHex(0x4a4ab0) : rgbHex(0xffffff));
    mini->setBorder(rgbaHex(0x00000033), 0.5F * u);
    // mockup mini(): a page = coloured head (red for a PDF, blue otherwise) over 5 grey lines; a sheet = green
    // header over 5 dashed rows; a picture shows its own colour.
    const bool sheet = peeks[i].kind == Peek::Sheet;
    for (std::size_t k = 0; k < m_miniLines[i].size(); ++k) {
      Box* line = m_miniLines[i][k];
      line->setVisible(!image);
      if (image) {
        continue;
      }
      const bool head = k == 0;
      if (sheet) {
        line->setPosition(head ? 0.0F : grid(4, u), head ? 0.0F : std::round((8.0F + 6.0F * static_cast<float>(k - 1)) * u));
        line->setSize(head ? w : w - grid(8, u), head ? grid(6, u) : grid(4, u));
        line->setRadii(head ? Radii(grid(3, u), grid(3, u), 0.0F, 0.0F) : Radii(0.0F));
        line->setFill(rgbHex(head ? 0x1a7f37 : 0xd5dae2));
      } else {
        line->setPosition(grid(6, u), std::round((head ? 4.0F : 9.0F + 4.0F * static_cast<float>(k - 1)) * u));
        line->setSize(head ? std::round(w * 0.6F - grid(6, u)) : w - grid(12, u), grid(2, u));
        line->setRadii(Radii(0.0F));
        line->setFill(rgbHex(head ? (peeks[i].kind == Peek::Pdf ? 0xd93025 : 0x2a6fd8) : 0xc3c8d2));
      }
    }
    Image* picture = m_miniThumbs[i];
    const TextureHandle handle = m_miniThumbPaths[i].empty() ? TextureHandle{} : m_thumbs->peek(m_miniThumbPaths[i], thumbPx);
    picture->setVisible(handle.id != 0);
    if (handle.id != 0) {
      picture->setExternalTexture(renderer, handle);
      picture->setPosition(0.0F, 0.0F);
      picture->setSize(w, h);
      picture->setRadius(grid(3, u));
    }
    mini->setTransformOrigin(w / 2.0F, h / 2.0F);
    mini->setRotation(deg * static_cast<float>(M_PI) / 180.0F);
    mini->setVisible(true);
  }
  std::shared_ptr<FileArt> front = iconTexture(renderer, "folder-front", px);
  m_front->setExternalTexture(renderer, front->handle);
  m_frontArt = std::move(front);
  m_front->setPosition(0.0F, 0.0F);
  m_front->setSize(m_size, m_size);
  m_front->setVisible(true);
}

PlaceIcon::PlaceIcon(std::string asset, float size)
    : m_asset(std::move(asset)), m_size(size) {
  m_image = static_cast<Image*>(addChild(std::make_unique<Image>()));
  m_image->setSize(size, size);
  setSize(size, size);
}

void PlaceIcon::doLayout(Renderer& renderer) {
  const int px = static_cast<int>(std::ceil(m_size * renderer.renderScale()));
  if (px != m_loadedPx) {
    std::shared_ptr<FileArt> art = iconTexture(renderer, m_asset, px);
    m_image->setExternalTexture(renderer, art->handle);
    m_art = std::move(art);
    m_loadedPx = px;
  }
  m_image->setSize(m_size, m_size);
  m_image->layout(renderer);
}
