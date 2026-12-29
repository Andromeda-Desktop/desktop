#include "overview/app_icons.h"

#include "util/main_loop_worker.h"
#include "protocols/xdg_dirs.h"
#include "scene/text_buffer.h"

#include <array>
#include <cstdint>
#include <cairo.h>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <librsvg/rsvg.h>
#include <optional>
#include <vector>

extern "C" {
#include <wlr/types/wlr_buffer.h>
}

namespace andromeda::ov {

  namespace {

    namespace fs = std::filesystem;
    using Surface = std::shared_ptr<cairo_surface_t>;

    std::string lower(std::string_view text) {
      std::string out(text);
      for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
      return out;
    }

    // XDG data dirs, user first.
    std::vector<fs::path> dataDirs() {
      std::vector<fs::path> dirs;
      dirs.emplace_back(xdg::dataHome());
      for (const std::string& dir : xdg::dataDirs()) {
        dirs.emplace_back(dir);
      }
      return dirs;
    }

    // The value of `key` in the file's first group, or empty.
    std::string keyValue(const fs::path& file, std::string_view key) {
      std::ifstream in(file);
      std::string line;
      bool first = true;
      while (std::getline(in, line)) {
        if (!line.empty() && line.front() == '[') {
          if (!first) {
            break;
          }
          first = false;
          continue;
        }
        if (line.size() > key.size() && line.compare(0, key.size(), key) == 0 && line[key.size()] == '=') {
          return line.substr(key.size() + 1);
        }
      }
      return {};
    }

    // The Icon= of the app's .desktop file: by file name, then by StartupWMClass; else the app id itself. An app picks
    // its own id: one that is a path would have this process read a file of the app's choice.
    std::string iconName(const std::string& appId, const std::vector<fs::path>& dirs) {
      if (appId.contains('/') || appId.starts_with('.')) {
        return {};
      }
      for (const std::string& name : {appId, lower(appId)}) {
        for (const fs::path& dir : dirs) {
          const fs::path file = dir / "applications" / (name + ".desktop");
          std::error_code ec;
          if (fs::is_regular_file(file, ec)) {
            if (std::string icon = keyValue(file, "Icon"); !icon.empty()) {
              return icon;
            }
          }
        }
      }
      const std::string wanted = lower(appId);
      for (const fs::path& dir : dirs) {
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(dir / "applications", ec)) {
          if (entry.path().extension() == ".desktop" && lower(keyValue(entry.path(), "StartupWMClass")) == wanted) {
            if (std::string icon = keyValue(entry.path(), "Icon"); !icon.empty()) {
              return icon;
            }
          }
        }
      }
      return lower(appId);
    }

    std::string gtkIconTheme() {
      const fs::path settings = fs::path(xdg::configHome()) / "gtk-3.0/settings.ini";
      std::ifstream in(settings);
      std::string line;
      while (std::getline(in, line)) {
        if (line.starts_with("gtk-icon-theme-name")) {
          const size_t eq = line.find('=');
          if (eq != std::string::npos) {
            std::string value = line.substr(eq + 1);
            std::erase_if(value, [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0 || c == '"'; });
            return value;
          }
        }
      }
      return {};
    }

    std::optional<fs::path> findIcon(const std::string& name, const std::vector<fs::path>& dirs, const std::string& theme) {
      std::error_code ec;
      if (name.empty()) {
        return std::nullopt;
      }
      if (name.starts_with('/')) { // from the Icon= of an installed app's file
        return fs::is_regular_file(name, ec) ? std::optional<fs::path>(name) : std::nullopt;
      }
      std::vector<std::string> themes;
      if (!theme.empty()) {
        themes.push_back(theme);
      }
      themes.emplace_back("Adwaita");
      themes.emplace_back("hicolor");
      std::vector<fs::path> roots;
      roots.emplace_back(xdg::home() + "/.icons");
      for (const fs::path& dir : dirs) {
        roots.push_back(dir / "icons");
      }
      // Scalable first; then the larger sizes, which scale down cleanly.
      static constexpr std::array kSizes = {"scalable", "512x512", "256x256", "128x128", "96x96", "64x64", "48x48", "32x32"};
      for (const std::string& from : themes) {
        for (const fs::path& root : roots) {
          if (!fs::is_directory(root / from, ec)) {
            continue;
          }
          for (const char* size : kSizes) {
            for (const char* ext : {".svg", ".png"}) {
              const fs::path file = root / from / size / "apps" / (name + ext);
              if (fs::is_regular_file(file, ec)) {
                return file;
              }
            }
          }
        }
      }
      for (const fs::path& dir : dirs) {
        for (const char* ext : {".svg", ".png"}) {
          const fs::path file = dir / "pixmaps" / (name + ext);
          if (fs::is_regular_file(file, ec)) {
            return file;
          }
        }
      }
      return std::nullopt;
    }

    // Of an icon's size by its header: a few kilobytes of PNG can hold gigabytes of pixels.
    bool smallPng(const fs::path& file) {
      constexpr std::uint32_t kLargest = 2048;
      std::ifstream in(file, std::ios::binary);
      std::array<unsigned char, 24> head{};
      if (!in.read(reinterpret_cast<char*>(head.data()), head.size())) {
        return false;
      }
      const auto at = [&](std::size_t i) {
        return std::uint32_t{head[i]} << 24 | std::uint32_t{head[i + 1]} << 16 | std::uint32_t{head[i + 2]} << 8 | head[i + 3];
      };
      return at(16) <= kLargest && at(20) <= kLargest;
    }

    Surface render(const fs::path& file, int px) {
      Surface out(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px), cairo_surface_destroy);
      cairo_t* cr = cairo_create(out.get());
      bool drawn = false;
      if (file.extension() == ".svg") {
        if (RsvgHandle* handle = rsvg_handle_new_from_file(file.c_str(), nullptr)) {
          const RsvgRectangle viewport{0, 0, static_cast<double>(px), static_cast<double>(px)};
          drawn = rsvg_handle_render_document(handle, cr, &viewport, nullptr) != 0;
          g_object_unref(handle);
        }
      } else {
        cairo_surface_t* png = smallPng(file) ? cairo_image_surface_create_from_png(file.c_str())
                                              : cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 0, 0);
        const int w = cairo_image_surface_get_width(png);
        const int h = cairo_image_surface_get_height(png);
        if (cairo_surface_status(png) == CAIRO_STATUS_SUCCESS && w > 0 && h > 0) {
          const double s = static_cast<double>(px) / std::max(w, h);
          cairo_scale(cr, s, s);
          cairo_set_source_surface(cr, png, (std::max(w, h) - w) / 2.0, (std::max(w, h) - h) / 2.0);
          cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
          cairo_paint(cr);
          drawn = true;
        }
        cairo_surface_destroy(png);
      }
      cairo_destroy(cr);
      cairo_surface_flush(out.get());
      return drawn ? out : nullptr;
    }

    struct Loaded {
      Surface surface;
      std::string theme;
    };

    std::size_t pixelBytes(const wlr_buffer& buffer) {
      return static_cast<std::size_t>(buffer.width) * static_cast<std::size_t>(buffer.height) * 4;
    }

  } // namespace

  AppIcons::AppIcons(wl_event_loop* loop) : m_worker(std::make_unique<MainLoopWorker>(loop, "andro-icons")) {}

  std::uint64_t AppIcons::subscribe(std::function<void()> changed) {
    m_listeners.emplace_back(m_nextListener, std::move(changed));
    return m_nextListener++;
  }

  void AppIcons::unsubscribe(std::uint64_t id) {
    std::erase_if(m_listeners, [id](const auto& listener) { return listener.first == id; });
  }

  void AppIcons::notify() {
    const auto listeners = m_listeners;
    for (const auto& [id, changed] : listeners) {
      changed();
    }
  }

  AppIcons::~AppIcons() {
    m_worker.reset();
    dropAll();
  }

  void AppIcons::dropAll() {
    for (const Entry& entry : m_entries) {
      if (entry.buffer != nullptr) {
        wlr_buffer_drop(entry.buffer);
      }
    }
    m_index.clear();
    m_entries.clear();
    m_bytes = 0;
    m_misses = 0;
  }

  void AppIcons::refreshTheme() {
    m_worker->post<std::string>([] { return gtkIconTheme(); }, [this](std::string theme) {
      if (noteTheme(std::move(theme))) {
        notify();
      }
    });
  }

  bool AppIcons::noteTheme(std::string theme) {
    if (m_theme == theme) {
      return false;
    }
    const bool replaced = m_theme.has_value();
    m_theme = std::move(theme);
    if (replaced) {
      dropAll();
    }
    return replaced;
  }

  wlr_buffer* AppIcons::get(std::string_view appId, int px) {
    if (appId.empty() || px <= 0) {
      return nullptr;
    }
    std::string key = std::string(appId) + "@" + std::to_string(px);
    if (auto it = m_index.find(key); it != m_index.end()) {
      m_entries.splice(m_entries.begin(), m_entries, it->second);
      return it->second->buffer;
    }
    if (!m_loading.insert(key).second) {
      return nullptr;
    }
    m_worker->post<Loaded>(
        [id = std::string(appId), px]() -> Loaded {
          const std::vector<fs::path> dirs = dataDirs();
          std::string theme = gtkIconTheme();
          const std::optional<fs::path> file = findIcon(iconName(id, dirs), dirs, theme);
          return {.surface = file.has_value() ? render(*file, px) : nullptr, .theme = std::move(theme)};
        },
        [this, key](Loaded loaded) {
          m_loading.erase(key);
          const bool dropped = noteTheme(std::move(loaded.theme));
          keep(key, loaded.surface != nullptr ? imageBuffer(loaded.surface.get()) : nullptr);
          if (dropped || loaded.surface != nullptr) {
            notify();
          }
        }
    );
    return nullptr;
  }

  void AppIcons::keep(std::string key, wlr_buffer* buffer) {
    if (buffer != nullptr) {
      m_bytes += pixelBytes(*buffer);
    } else {
      ++m_misses;
    }
    m_entries.push_front({.key = std::move(key), .buffer = buffer});
    m_index.emplace(m_entries.front().key, m_entries.begin());
    // The new entry stays, whatever its size: its listeners have not asked for it yet.
    for (auto it = m_entries.end(); --it != m_entries.begin() && (m_bytes > kMaxBytes || m_misses > kMaxMisses);) {
      if (it->buffer != nullptr) {
        if (m_bytes <= kMaxBytes) {
          continue;
        }
        m_bytes -= pixelBytes(*it->buffer);
        wlr_buffer_drop(it->buffer);
      } else {
        if (m_misses <= kMaxMisses) {
          continue;
        }
        --m_misses;
      }
      m_index.erase(it->key);
      it = m_entries.erase(it);
    }
  }

} // namespace andromeda::ov
