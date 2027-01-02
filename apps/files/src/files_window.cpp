#include "app/document_open_bus.h"
#include "files_window.h"

#include "drop_job_handoff.h"
#include "core/blocking_pool.h"
#include "i18n/i18n.h"
#include "image_loader.h" // the destructor of the text decoder
#include "photos_page.h"
#include "photo_save.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "server_url.h"
#include "app_chooser_sheet.h"
#include "open_with_menu.h"
#include "system/default_apps.h"
#include "conflict_sheet.h"
#include "connect_sheet.h"
#include "vault_sheet.h"
#include "core/input/key_chord.h"
#include "details_pane.h"
#include "job_pill.h"
#include "job_text.h"
#include "ui/controls/countdown_ring.h"
#include "tags.h"
#include "tag_manager_sheet.h"
#include "pane_stack.h"
#include "terminal_pane.h"
#include "select_pattern_sheet.h"
#include "smart_folder_sheet.h"
#include "exif_date.h"
#include "gallery_video.h"
#include "offline_map.h"
#include "render/animation/motion_service.h"
#include "render/scene/input_area.h"
#include "ui/controls/input.h"
#include "system/launch_context.h"
#include "system/open_terminal_here.h"
#include "service_menus.h"
#include "view_store.h"
#include "network_page.h"

#include "core/files/volumes.h"
#include "render/core/color.h"
#include "render/core/raw_preview.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "protocols/uri.h"
#include "share/share_menu.h"
#include "dbus/preview/quick_look_client.h"
#include "dbus/session_bus.h"
#include "core/deferred_call.h"
#include "core/files/file_info.h"
#include "core/input/key_modifiers.h"
#include "ui/files/file_cells.h"
#include "ui/files/file_format.h"
#include "ui/files/file_gallery.h"
#include "ui/files/type_ahead.h"
#include "ui/files/this_pc.h"
#include "core/log.h"
#include "ui/files/file_browser.h"
#include "files_app.h"
#include "render/core/renderer.h"
#include "ui/builders.h"
#include "util/file_utils.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/drag_and_drop.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/surface.h"
#include <wayland-client-core.h>
#include "wayland/drag_icon_surface.h"
#include "wayland/wayland_connection.h"
#include "wayland/toplevel_surface.h"
#include "wayland/wayland_seat.h"
#include "tokens/dialog.h"
#include "tokens/files.h"

#include <algorithm>
#include <map>
#include <cmath>
#include <cstdio>
#include <utility>
#include <format>
#include <sstream>
#include <cctype>
#include <fcntl.h>
#include <fstream>
#include <thread>
#include <sys/xattr.h>
#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>
#include <glib.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace fs = std::filesystem;

namespace {
  // Mockup .ib.fill: a 32 circle in the header, fill_1 while what it switches is on.
  Button::ButtonPalette switchPalette(bool on) {
    const Button::ButtonStateColors off{.bg = clearColorSpec(), .border = clearColorSpec(),
                                        .label = colorSpecFromRole(ColorRole::Label1)};
    Button::ButtonStateColors filled = off;
    filled.bg = colorSpecFromRole(ColorRole::Fill1);
    Button::ButtonStateColors pressed = off;
    pressed.bg = colorSpecFromRole(ColorRole::Fill2);
    return {.normal = on ? filled : off, .hover = filled, .pressed = pressed, .disabled = off};
  }

  // A Google motion photo keeps an MP4 after the JPEG data (MotionPhoto / MicroVideo). Its start is the last "ftyp"
  // box with a plausible size and brand; the tail goes to a private runtime file the media helper can open. Blocks:
  // runs on a worker thread. Empty when the photo has no video.
  fs::path cutMotionVideo(const fs::path& photo) {
    constexpr std::uintmax_t kMaxBytes = 64ULL << 20;
    std::error_code ec;
    const auto size = fs::file_size(photo, ec);
    if (ec || size < 64 || size > kMaxBytes) {
      return {};
    }
    std::ifstream in(photo, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) {
      return {};
    }
    std::size_t start = std::string::npos;
    for (std::size_t at = bytes.find("ftyp", 8); at != std::string::npos; at = bytes.find("ftyp", at + 4)) {
      const auto u8 = [&](std::size_t i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])); };
      const std::uint32_t box = (u8(at - 4) << 24) | (u8(at - 3) << 16) | (u8(at - 2) << 8) | u8(at - 1);
      const std::string_view brand = std::string_view(bytes).substr(at + 4, 4);
      if (box >= 16 && box <= 64 && at + 4 + 4 <= bytes.size() &&
          (brand == "mp42" || brand == "isom" || brand == "mp41" || brand == "avc1" || brand == "iso5" || brand == "iso6")) {
        start = at - 4;
      }
    }
    if (start == std::string::npos) {
      return {};
    }
    const std::string runtime = xdg::runtimeDir();
    const fs::path dir = fs::path(runtime.empty() ? "/tmp" : runtime) / "andromeda-files";
    fs::create_directories(dir, ec);
    fs::permissions(dir, fs::perms::owner_all, ec);
    // One file per process, replaced by rename: a helper still reading the previous one keeps its inode.
    const fs::path out = dir / std::format("motion-{}.mp4", ::getpid());
    const fs::path tmp = dir / std::format("motion-{}.mp4.part", ::getpid());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
      return {};
    }
    const std::string_view video = std::string_view(bytes).substr(start);
    bool ok = true;
    for (std::size_t done = 0; ok && done < video.size();) {
      const ssize_t n = ::write(fd, video.data() + done, video.size() - done);
      ok = n > 0;
      done += ok ? static_cast<std::size_t>(n) : 0;
    }
    ok = ::close(fd) == 0 && ok;
    if (!ok || ::rename(tmp.c_str(), out.c_str()) != 0) {
      ::unlink(tmp.c_str());
      return {};
    }
    return out;
  }

  // The Gallery Info card content (mockup section 15). Blocks on file reads: runs on a worker thread.
  FileGallery::PhotoInfo readPhotoInfo(const fs::path& path, int mapW, int mapH, float scale,
                                       const std::vector<std::string>& tags) {
    FileGallery::PhotoInfo info;
    info.name = path.filename().string();
    std::string ext = path.extension().string();
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (!ext.empty()) {
      ext.erase(0, 1);
    }
    const bool exifType = ext == "JPG" || ext == "JPEG" || ext == "TIF" || ext == "TIFF" || raw_preview::isRaw(ext);
    PhotoExif exif = exifType ? readPhotoExif(path) : PhotoExif{};
    if (exif.width == 0 && raw_preview::isRaw(ext)) {
      if (const auto camera = raw_preview::read(path)) {
        const bool lies = camera->orientation >= ImageOrientation::Transpose;
        exif.width = lies ? camera->height : camera->width;
        exif.height = lies ? camera->width : camera->height;
      }
    }
    std::error_code ec;
    const auto bytes = fs::file_size(path, ec);
    info.kind = ext == "JPG" ? std::string("JPEG") : ext;
    if (exif.width > 0 && exif.height > 0) {
      info.kind += std::format(" · {} × {}", exif.width, exif.height);
    }
    if (!ec) {
      info.kind += " · " + formatFileSize(bytes);
    }
    if (!exif.camera.empty()) {
      info.chips.push_back(exif.camera);
    }
    if (exif.fNumber && *exif.fNumber > 0.0) {
      info.chips.push_back(std::format("ƒ/{:g}", std::round(*exif.fNumber * 10.0) / 10.0));
    }
    if (exif.exposureSeconds && *exif.exposureSeconds > 0.0) {
      const double e = *exif.exposureSeconds;
      info.chips.push_back(e < 1.0 ? std::format("1/{} s", std::lround(1.0 / e)) : std::format("{:g} s", e));
    }
    if (exif.iso) {
      info.chips.push_back(std::format("ISO {}", *exif.iso));
    }
    if (exif.focalMm && *exif.focalMm > 0.0) {
      info.chips.push_back(std::format("{} mm", std::lround(*exif.focalMm)));
    }
    if (exif.gps) {
      auto map = offline_map::render(exif.gps->first, exif.gps->second, mapW, mapH, scale);
      info.mapBgra = std::move(map.bgra);
      info.mapWidth = map.width;
      info.mapHeight = map.height;
      info.place = offline_map::placeName(exif.gps->first, exif.gps->second);
    }
    if (exif.taken) {
      // The EXIF wall time comes back as UTC (exif_date.h): show it as written, no zone shift.
      const auto minute = std::chrono::floor<std::chrono::minutes>(*exif.taken);
      const std::chrono::year_month_day day{std::chrono::floor<std::chrono::days>(minute)};
      info.rows.emplace_back(i18n::tr("files.info.taken"), std::format("{} {:%b %Y, %H:%M}", static_cast<unsigned>(day.day()), minute));
    }
    // Browsers record where a download came from (freedesktop user.xdg.origin.url).
    std::array<char, 2048> origin{};
    const ssize_t n = ::getxattr(path.c_str(), "user.xdg.origin.url", origin.data(), origin.size() - 1);
    if (n > 0) {
      std::string url(origin.data(), static_cast<std::size_t>(n));
      const auto scheme = url.find("://");
      const auto host = scheme == std::string::npos ? std::string() : url.substr(scheme + 3, url.find('/', scheme + 3) - scheme - 3);
      if (!host.empty()) {
        info.rows.emplace_back(i18n::tr("files.info.from"), host);
      }
    }
    fs::path folder = path.parent_path();
    std::string where;
    if (const char* home = std::getenv("HOME"); home != nullptr && folder.string().starts_with(std::string(home) + "/")) {
      for (const auto& part : folder.lexically_relative(home)) {
        where += (where.empty() ? "" : " › ") + part.string();
      }
    } else {
      where = folder.string();
    }
    info.original = photo_save::originalOf(path).value_or(fs::path());
    info.rows.emplace_back(i18n::tr("files.info.folder"), where.empty() ? i18n::tr("files.info.home") : where);
    if (!tags.empty()) {
      std::string joined;
      for (const auto& t : tags) {
        joined += (joined.empty() ? "" : ", ") + t;
      }
      info.rows.emplace_back(i18n::tr("files.info.tags"), joined);
    }
    return info;
  }
} // namespace

namespace {
  constexpr std::string_view kOpenInCommand = "open-in:"; // + FilesWindow::OpenIn
  constexpr std::string_view kShowInFilesCommand = "photos.show-in-files";
  constexpr std::string_view kScriptCommand = "script:";   // + index in m_scripts
  constexpr std::size_t kTagEntryBase = 1000; // menu entry ids of the Tags submenu rows

  constexpr const char* kSplitShare = "/files/split_share";
  constexpr float kPaneMin = 200.0F; // logical px of the narrowest pane a drag of the divider leaves

  // The picture types a drop or a paste saves, the one that loses nothing first, with the new file's ending.
  constexpr std::array kPictures{std::pair<std::string_view, std::string_view>{"image/png", ".png"},
                                 std::pair<std::string_view, std::string_view>{"image/webp", ".webp"},
                                 std::pair<std::string_view, std::string_view>{"image/jpeg", ".jpg"}};

  // A template's menu symbol by its file kind.
  std::string templateGlyph(const fs::path& file) {
    gboolean uncertain = FALSE;
    gchar* type = g_content_type_guess(file.c_str(), nullptr, 0, &uncertain);
    const std::string mime = type != nullptr ? type : "";
    g_free(type);
    if (mime.find("spreadsheet") != std::string::npos) {
      return "table";
    }
    if (mime.find("presentation") != std::string::npos) {
      return "presentation";
    }
    if (mime.starts_with("image/")) {
      return "photo";
    }
    if (mime.starts_with("text/") || mime.find("document") != std::string::npos) {
      return "file-text";
    }
    return "file";
  }

  // Mockup §4 .mi .k: "Ctrl I", "⏎", "Del" (keys spaced, no "+").
  std::string menuShortcut(const KeyChord& chord) {
    std::string text = keyChordDisplayLabel(chord);
    for (std::size_t at = text.find(" + "); at != std::string::npos; at = text.find(" + ", at)) {
      text.replace(at, 3, " ");
    }
    if (text == "Enter" || text == "Return") {
      return "⏎";
    }
    if (const auto at = text.rfind("Delete"); at != std::string::npos && at + 6 == text.size()) {
      text.replace(at, 6, "Del");
    }
    return text;
  }
  // `pattern` with the number where it has "{n}".
  std::function<std::string(int)> numberedName(std::string pattern) {
    return [pattern = std::move(pattern)](int n) {
      std::string name = pattern;
      if (const auto at = name.find("{n}"); at != std::string::npos) {
        name.replace(at, 3, std::to_string(n));
      }
      return name;
    };
  }

  // `first`, or the first of the numbered names that nothing in `folder` has. It reads the folder: off the main thread.
  std::string freeName(const fs::path& folder, std::string first, const std::function<std::string(int)>& numbered) {
    std::error_code ec;
    for (int n = 2; fs::exists(fs::symlink_status(folder / first, ec)); ++n) {
      first = numbered(n);
    }
    return first;
  }

  constexpr float kTerminalMinView = 160.0F; // logical px of file view kept above the terminal pane
  constexpr std::size_t kRecentsMax = 200; // recently-used.xbel from other tools can hold thousands
  // What recently-used.xbel lists, the last used first.
  std::vector<fs::path> recentlyUsed(const std::string& file) {
    std::vector<fs::path> out;
    GBookmarkFile* bookmarks = g_bookmark_file_new();
    if (g_bookmark_file_load_from_file(bookmarks, file.c_str(), nullptr)) {
      gsize count = 0;
      gchar** uris = g_bookmark_file_get_uris(bookmarks, &count);
      // The file keeps entries in the order they were added: newest use first, by visited (else modified) time.
      std::vector<std::pair<gint64, std::string>> byUse;
      for (gsize i = 0; i < count; ++i) {
        GDateTime* visited = g_bookmark_file_get_visited_date_time(bookmarks, uris[i], nullptr);
        GDateTime* modified = visited == nullptr ? g_bookmark_file_get_modified_date_time(bookmarks, uris[i], nullptr)
                                                 : nullptr;
        GDateTime* when = visited != nullptr ? visited : modified;
        byUse.emplace_back(when != nullptr ? g_date_time_to_unix(when) : 0, uris[i]);
      }
      g_strfreev(uris);
      std::ranges::sort(byUse, std::greater<>{}, &std::pair<gint64, std::string>::first);
      for (const auto& [when, uri] : byUse) {
        if (const auto path = uri::pathFromFileUri(uri)) {
          out.emplace_back(*path);
        }
      }
    }
    g_bookmark_file_free(bookmarks);
    return out;
  }

  // Rows of the paths that are there, at most `most`; absolute names, so a row opens as a path.
  std::vector<std::shared_ptr<const FileInfo>>
  rowsOf(const std::vector<fs::path>& paths, std::size_t most, bool folders) {
    std::vector<std::shared_ptr<const FileInfo>> rows;
    for (const fs::path& path : paths) {
      if (rows.size() >= most) {
        break;
      }
      if (auto info = statFile(path); info.has_value() && (folders || !info->isDir)) {
        info->setNameKeepLabel(path.string());
        rows.push_back(std::make_shared<const FileInfo>(std::move(*info)));
      }
    }
    return rows;
  }
  // The DCIM folder `here` is or is in, or empty.
  fs::path enclosingDcim(const fs::path& here) {
    for (fs::path p = here; !p.empty(); p = p.parent_path()) {
      if (p.filename() == "DCIM") {
        return p;
      }
      if (p == p.root_path()) {
        break;
      }
    }
    return {};
  }
} // namespace

namespace {
  constexpr Logger kLog("files");
  constexpr auto kToastTime = std::chrono::seconds(5);
  constexpr auto kDoubleClick = std::chrono::milliseconds(400); // as in FileBrowser
  constexpr auto kIndexCatchUp = std::chrono::seconds(1); // the index reads a change 200 ms after the last one

  std::string uriFor(const fs::path& path) {
    return path.is_absolute() ? uri::fileUri(path.string()) : std::string{};
  }

  // The launched app activates its window with this token; without one the compositor only marks it urgent.
  app_launch::Minter tokenFor(const WaylandConnection& wayland, wl_surface* surface) {
    return [&wayland, surface](const std::string& appId) { return wayland.requestActivationToken(surface, appId); };
  }


  std::vector<fs::path> parseUriList(const std::string& data) {
    std::vector<fs::path> out;
    std::size_t start = 0;
    while (start < data.size()) {
      std::size_t end = data.find('\n', start);
      if (end == std::string::npos) {
        end = data.size();
      }
      std::string line = data.substr(start, end - start);
      start = end + 1;
      while (!line.empty() && (line.back() == '\r' || line.back() == '\0')) {
        line.pop_back();
      }
      if (line.empty() || line.front() == '#') {
        continue;
      }
      if (auto file = uri::pathFromFileUri(line)) {
        out.emplace_back(*file);
      }
    }
    return out;
  }

  bool sameDevice(const fs::path& a, const fs::path& b) {
    struct stat sa {};
    struct stat sb {};
    return ::stat(a.c_str(), &sa) == 0 && ::stat(b.c_str(), &sb) == 0 && sa.st_dev == sb.st_dev;
  }

  // Asks the header for a width that suits a typed path, then takes what it gets.
  class PathFieldSlot final : public Flex {
  public:
    explicit PathFieldSlot(float wanted) : m_wanted(wanted) { setDirection(FlexDirection::Horizontal); }

  protected:
    LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override {
      const LayoutSize size = Flex::doMeasure(renderer, constraints);
      return constraints.constrain(LayoutSize{.width = m_wanted, .height = size.height});
    }

  private:
    float m_wanted;
  };

  // Of a pane that comes or goes: with reduced motion it fades (PaneStack::show).
  desk::motion::SpringConfig paneSpring() {
    return Style::spring(MotionService::instance().reduced() ? Tokens::springFade : Tokens::springMove);
  }
} // namespace

FilesWindow::FilesWindow(FilesApp& app, AppWindow& window, fs::path location, Mode mode)
    : m_app(app), m_photos(mode == Mode::Photos), m_window(window),
      m_toast(window.animations(), [this] { m_window.invalidate(); }, [this] { syncToast(); }) {
  if (mode == Mode::Picker) {
    m_picker.emplace();
  }
  m_detailsOpen = detailsPreference(m_app.settings());
  FileBrowser::Host host{
      .invalidate = [this] { m_window.invalidate(); },
      .rebuild = [this] { m_window.requestRebuild(); },
      .openFile =
          [this](const fs::path& path) {
            if (m_picker.has_value()) {
              if (m_picker->request.kind == PickerPortal::Request::Kind::Save) {
                if (path.parent_path() != this->location()) {
                  go(path.parent_path());
                }
                setPickerName(path.filename().string());
                return;
              }
              if (m_picker->request.kind == PickerPortal::Request::Kind::Open && !m_picker->request.directory) {
                pickerAccept();
              }
              return;
            }
            if (ArchiveListing::isArchive(path)) {
              openArchive(path); // archives open like folders (mockup section 8)
              return;
            }
            // Browsing in Files should survive opening a photo, and Open should
            // honor the user's default app. Only the Photos window opens inline.
            if (m_photos && m_browser->openInGallery(path)) {
              return;
            }
            GError* error = nullptr;
            const auto alive = std::weak_ptr(m_alive);
            if (!app_launch::openUri(uriFor(path), tokenFor(m_app.loop().wayland(), m_window.wlSurface()), &error,
                                    nativePlayerOpen())) {
              if (alive.expired()) {
                g_clear_error(&error);
                return;
              }
              showToast(i18n::tr("files.window.cant-open", "name", path.filename().string()), false);
              kLog.warn("open {}: {}", path.string(), error != nullptr ? error->message : "?");
              g_clear_error(&error);
            }
          },
      .changed = [this] { onBrowserChanged(); },
      .modifiers = [this] { return m_app.loop().wayland().keyboardModifiers(); },
      .menu = [this](std::size_t index, float x, float y) { showItemMenu(index, x, y); },
      .backgroundMenu = [this](float x, float y) { showBackgroundMenu(x, y); },
      .placeMenu = [this](const FileBrowser::Place& place, float x, float y) { showPlaceMenu(place, x, y); },
      .placeOpened = [this] { m_window.sidebarChosen(); },
      .pathTyped =
          [this](const std::string& path) {
            // Runs inside the search field's own change callback, and the path field takes the focus from it.
            DeferredCall::callLater([this, path, alive = std::weak_ptr<bool>(m_alive)] {
              if (!alive.expired()) {
                openPathField(path);
              }
            });
          },
      .startDrag =
          [this](const std::vector<fs::path>& dragged) {
            DragAndDrop* dnd = m_app.loop().wayland().dragAndDrop();
            if (dnd == nullptr || m_window.wlSurface() == nullptr) {
              return false;
            }
            const std::vector<fs::path> paths = dragOutOfArchive(dragged);
            std::string uris;
            std::string text;
            for (const fs::path& p : paths) {
              uris += uriFor(p) + "\r\n";
              text += (text.empty() ? "" : "\n") + p.string();
            }
            m_dragIcon.reset();
            if (m_window.surface() == nullptr) {
              return false;
            }
            m_dragImage = m_browser->buildDragImage(m_window.surface()->renderTarget().renderer());
            const auto size = static_cast<std::uint32_t>(std::ceil(m_browser->dragImageSize()));
            auto icon = std::make_unique<DragIconSurface>(m_app.loop().wayland(), size, size,
                                                          std::max(1, static_cast<int>(std::ceil(m_window.uiScale()))));
            icon->setRenderContext(&m_app.loop().renderContext());
            icon->setPrepareFrameCallback([this, raw = icon.get()](bool, bool) {
              m_app.loop().renderContext().makeCurrent(raw->renderTarget());
              if (m_dragImage != nullptr) {
                m_dragImage->layout(raw->renderTarget().renderer());
              }
            });
            icon->setSceneRoot(m_dragImage.get());
            if (icon->initialize()) {
              m_dragIcon = std::move(icon);
            }
            return dnd->startDrag(m_window.wlSurface(), m_app.loop().wayland().lastInputSerial(),
                                  {.mimeTypes = {uri::kUriListMime, "text/plain;charset=utf-8", "text/plain"},
                                   .data = [uris, text](const std::string& mime) { return mime == uri::kUriListMime ? uris : text; },
                                   // Root's items leave an admin folder only as copies, into any app.
                                   .actions = adminHere() != nullptr ? DragAndDrop::Copy
                                                                     : DragAndDrop::Copy | DragAndDrop::Move | DragAndDrop::Ask,
                                   .icon = m_dragIcon != nullptr ? m_dragIcon->wlSurface() : nullptr,
                                   .finished =
                                       [this, alive = std::weak_ptr<bool>(m_alive)](std::uint32_t, bool) {
                                         if (!alive.expired()) {
                                           m_browser->dragEnded();
                                           // The compositor may still draw the icon this frame: drop it after.
                                           DeferredCall::callLater([this, alive] {
                                             if (!alive.expired()) {
                                               m_dragIcon.reset();
                                               m_dragImage.reset();
                                             }
                                           });
                                         }
                                       }});
          },
      .focus = [this](InputArea* area) { m_window.input().setFocus(area); },
      .modal = [this] { return m_window.hasSheet(); },
      .rename =
          [this](const fs::path& path, const std::string& name, std::function<void(const std::string&)> done) {
            if (AdminView* admin = adminHere()) {
              admin->rename(path, name, std::move(done));
              return;
            }
            FileOpsClient* ops = m_app.fileOps();
            if (ops == nullptr) {
              done(i18n::tr("files.window.no-file-ops-dot"));
              return;
            }
            ops->rename(path, name, [this, alive = std::weak_ptr<bool>(m_alive), done, path, name](const std::string& job,
                                                                                     const std::string& error) {
              if (alive.expired()) {
                return;
              }
              if (job.empty()) {
                done(error.empty() ? i18n::tr("files.window.name-not-changed") : error);
                return;
              }
              m_jobs.insert(job);
              m_renameDone[job] = [done](const std::string& err) { done(err); };
            });
          },
      .quickLook = [this](const fs::path& path) { quickLook(path, true); },
      // The Gallery is full-bleed (mockup §15): the sidebar folds away while it shows.
      .viewChanged =
          [this](FileBrowser::View view) {
            if (m_photosPage != nullptr) {
              m_photosPage->viewChanged(view);
            } else if (!m_photos) {
              m_window.setSidebarDocked(m_sidebarWanted && view != FileBrowser::View::Gallery);
            }
          },
      .barActions = [this](Flex& row, float s) { fillCommandBar(row, s); },
      .headerButtons =
          [this](Flex& row, float s) {
            m_pillAnchor = nullptr;
            m_pillRing = nullptr;
            const auto addDetailsButton = [&] {
              auto details = std::make_shared<Button*>(nullptr);
              m_detailsButton = details;
              row.addChild(ui::button({
                  .out = details.get(),
                  .glyph = std::string("info-circle"),
                  .glyphSize = Tokens::sizeSymbol * s,
                  .variant = ButtonVariant::Ghost,
                  .customPalette = switchPalette(detailsShown()),
                  .tooltip = i18n::tr("files.window.details-tip"),
                  .radius = Tokens::sizeControlM * s / 2.0F,
                  .width = Tokens::sizeControlM * s,
                  .height = Tokens::sizeControlM * s,
                  .onClick = [this, details] { toggleDetails(); },
              }));
            };
            if (m_picker.has_value()) {
              auto folder = std::make_shared<Button*>(nullptr);
              m_folderButton = folder;
              row.addChild(ui::button({
                  .out = folder.get(),
                  .text = i18n::tr("files.picker.new-folder"),
                  .glyph = std::string("folder-plus"),
                  .fontSize = Style::fontSizeBody * s,
                  .glyphSize = Tokens::sizeSymbol * s,
                  .variant = ButtonVariant::Default,
                  .paddingH = Tokens::spaceP8 * s,
                  .height = Tokens::sizeControlM * s,
                  .onClick = [this, folder] { newFolder(); },
              }));
              updateFolderButton();
              if (m_picker->request.kind == PickerPortal::Request::Kind::Open) {
                addDetailsButton();
              }
              return;
            }
            if (const auto jobs = pillJobs(); !jobs.empty()) {
              row.addChild(job_pill::pill(
                  jobs, s,
                  [this, alive = std::weak_ptr<bool>(m_alive)] {
                    DeferredCall::callLater([this, alive] {
                      if (!alive.expired()) {
                        openJobsPopover();
                      }
                    });
                  },
                  &m_pillAnchor, &m_pillRing));
            }
            // Host buttons collapse from the end. Keep the pane toggle reachable while it yields.
            addDetailsButton();
            row.addChild(ui::button({
                .glyph = std::string("layout-columns"),
                .glyphSize = Tokens::sizeSymbol * s,
                .variant = ButtonVariant::Ghost,
                .customPalette = switchPalette(m_panes[1] != nullptr),
                .tooltip = i18n::tr("files.window.split-tip"),
                .radius = Tokens::sizeControlM * s / 2.0F,
                .width = Tokens::sizeControlM * s,
                .height = Tokens::sizeControlM * s,
                .onClick = [this] { DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
                  if (!alive.expired()) {
                    toggleSplit();
                  }
                }); },
            }));
            if (m_panes[1] != nullptr) {
              row.addChild(ui::button({
                  .glyph = std::string("arrows-diff"),
                  .glyphSize = Tokens::sizeSymbol * s,
                  .variant = ButtonVariant::Ghost,
                  .customPalette = switchPalette(m_compareOn),
                  .tooltip = i18n::tr("files.window.compare-tip"),
                  .radius = Tokens::sizeControlM * s / 2.0F,
                  .width = Tokens::sizeControlM * s,
                  .height = Tokens::sizeControlM * s,
                  .onClick = [this] { toggleCompare(); },
              }));
              if (m_compareOn) {
                // Mockup §16: "Sync Left → Right" on the side the copy goes to; here it follows the active pane.
                row.addChild(ui::button({
                    .text = i18n::tr(m_activePane == 0 ? "files.window.sync-lr" : "files.window.sync-rl"),
                    .variant = ButtonVariant::Default,
                    .onClick = [this] { syncCompare(); },
                }));
              }
            }
            auto terminal = std::make_shared<Button*>(nullptr);
            m_terminalButton = terminal;
            row.addChild(ui::button({
                .out = terminal.get(),
                .glyph = std::string("terminal-2"),
                .glyphSize = Tokens::sizeSymbol * s,
                .variant = ButtonVariant::Ghost,
                .customPalette = switchPalette(m_terminalOpen),
                .tooltip = i18n::tr("files.window.terminal-tip"),
                .radius = Tokens::sizeControlM * s / 2.0F,
                .width = Tokens::sizeControlM * s,
                .height = Tokens::sizeControlM * s,
                .onClick = [this, terminal] { toggleTerminal(); },
            }));
          },
  };
  m_host = std::move(host);
  m_sidebarWanted = m_window.sidebarDocked(); // the saved choice
  makePane(0);
  m_browser = m_panes[0].get();
  if (m_photos) {
    m_photosPage = std::make_unique<PhotosPage>(m_app, m_window, *m_browser, PhotosPage::Host{
        .menu = [this](std::size_t row, float x, float y) { showItemMenu(row, x, y); },
        .drag = [this] { return m_host.startDrag(selectedPaths()); },
        .action = [this](std::string_view action, float x, float y) { photosAction(action, x, y); },
    });
    m_window.setTitleSlotBuilder([this] { return m_photosPage->buildHeader(m_window.uiScale()); });
  } else {
    m_window.setSidebarBuilder([this](Renderer&, float width, float) {
      m_browser->setScale(m_window.uiScale());
      return m_browser->buildSidebar(width);
    });
    m_window.setHeaderAccessoryBuilder([this] {
      auto accessory = m_browser->buildHeaderAccessory(isPicker());
      m_window.setHeaderSearchMode(m_browser->searchMode());
      return accessory;
    });
  }
  m_window.setContentBuilder([this](Renderer& renderer, float w, float h) { return buildContent(renderer, w, h); });
  m_window.setContentSlide([this](float shown, float /*far*/) {
    if (m_stack == nullptr) {
      return PaneContent::Leading;
    }
    m_stack->setShownWidth(shown);
    showPanes();
    return PaneContent::Placed;
  });
  m_window.setContentSizeCallback([this](float width, float /*height*/) {
    // The scene that a resize ends with is built for its size.
    if (m_terminal != nullptr && !m_window.contentSizeMoving()) {
      m_terminal->setWidth(width);
    }
  });
  m_window.setCloseGuard([this] {
    if (unsavedPhoto() == nullptr) {
      return true;
    }
    closeAfterPhotos();
    return false;
  });
  m_window.setLayoutCallback([this] {
    showPanes();
    if (std::exchange(m_hoverStale, false)) {
      m_window.input().syncPointerHover();
    }
    static const bool geometry = std::getenv("DESK_FILES_GEOMETRY") != nullptr;
    if (geometry && m_photosPage != nullptr) {
      m_photosPage->logGeometry();
    }
    if (const auto live = m_folderButton.lock(); geometry && live && *live && (*live)->visible()) {
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(*live, (*live)->width() / 2, (*live)->height() / 2, x, y);
      kLog.debug("geometry new-folder {} {}", static_cast<int>(x), static_cast<int>(y));
    }
    if (std::exchange(m_resizeJobs, false)) {
      // Out of the rebuild; the new pill has its place and width by now.
      DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
        const auto jobs = pillJobs();
        if (!alive.expired() && m_pillAnchor != nullptr && m_window.popoverOpen() && !jobs.empty()) {
          m_window.resizePopover(m_pillAnchor, job_pill::kPopoverWidth, job_pill::popoverHeight(jobs.size()));
        }
      });
    }
  });
  if (!m_photos) {
    m_window.setTitleClick([this] { openPathField(""); });
  }
  if (headerPath()) {
    m_window.setTitleSlotBuilder([this] {
      m_browser->setScale(m_window.uiScale());
      return m_pathEditing ? buildPathField(m_window.uiScale()) : m_browser->buildHeaderPath();
    });
    m_window.setHeaderAccessoryWidths([this](Renderer& renderer) {
      return AppWindow::HeaderAccessoryWidths{.floor = Tokens::sizeControlM * m_window.uiScale(),
                                              .keep = m_browser->headerAccessoryPreferred(renderer)};
    });
  }
  // The focused terminal pane takes the keys before the window's shortcuts, except F-keys and Alt chords that are
  // commands here: F4 has to hide the pane it opened.
  m_window.setFirstKeyHandler([this](const KeyboardEvent& event) {
    if (const auto* at = m_window.input().focusedArea(); (at == nullptr || (at->textInputClient() == nullptr && !at->capturesAllKeys())) &&
        m_browser->photoEditKey(event)) {
      return true; // before the commands: Ctrl+Z takes back a step of the edit, and Delete deletes nothing
    }
    if (event.pressed && event.repeat && event.sym == XKB_KEY_F3) {
      return true; // a held key must not open and close the second pane over and over
    }
    const bool functionKey = event.sym >= XKB_KEY_F1 && event.sym <= XKB_KEY_F35;
    const bool alt = (event.modifiers & (KeyMod::Alt | KeyMod::Ctrl)) == KeyMod::Alt;
    if (event.pressed && !event.preedit && (functionKey || alt) && terminalFocused() &&
        m_app.commands().handleKey(event.sym, event.modifiers)) {
      return true;
    }
    if (event.pressed && !event.preedit && event.sym == XKB_KEY_Escape && m_detailsAsked && !m_detailsFits) {
      m_detailsAsked = false;
      syncDetails();
      return true;
    }
    if (m_picker && event.pressed && !event.preedit && !event.modifiers &&
        (event.sym == XKB_KEY_Return || event.sym == XKB_KEY_KP_Enter || event.sym == XKB_KEY_space)) {
      const auto* focus = m_window.input().focusedArea();
      if (focus && focus != m_browser->focusArea() && !focus->textInputClient() && !focus->capturesAllKeys()) {
        m_window.input().keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
        return true;
      }
    }
    return m_terminalOpen && m_terminal != nullptr && m_terminal->key(event);
  });
  m_window.setKeyHandler([this](const KeyboardEvent& event) {
    if (m_photosPage != nullptr) {
      return m_photosPage->onKey(event) || m_browser->onKey(event);
    }
    // "/" or "~" typed in the list starts a path (Finder, GTK); search and rename fields take the key before this.
    if (event.pressed && (event.utf32 == '/' || event.utf32 == '~') && (event.modifiers & (KeyMod::Ctrl | KeyMod::Alt)) == 0 &&
        !renaming()) {
      openPathField(event.utf32 == '/' ? std::string("/") : std::string("~/"));
      return true;
    }
    // Alt+Enter = Properties (Windows, Dolphin), besides Ctrl+I (Finder).
    if (event.pressed && !event.repeat && (event.sym == XKB_KEY_Return || event.sym == XKB_KEY_KP_Enter) &&
        (event.modifiers & (KeyMod::Ctrl | KeyMod::Alt | KeyMod::Shift)) == KeyMod::Alt) {
      return m_app.commands().isEnabled("file.info") && m_app.commands().run("file.info");
    }
    if (event.pressed && m_app.keyFreed(event.sym, event.modifiers)) {
      return false; // the list handles some of the default shortcuts too
    }
    return m_browser->onKey(event);
  });
  m_window.setActiveCallback([this](bool active) {
    m_browser->setActive(active);
    m_active = active;
    placeUsed();
    if (active && isPicker()) {
      syncPickerDirectory(true);
    }
    if (active) {
      m_app.readAndroidPlaces();
      const AndroidPlace* place = androidPlaceOf(m_app.androidPlaces(), m_browser->location());
      if (place != nullptr && place->path == m_browser->location() && place->roots == 0) {
        m_browser->reload(); // back from the sign-in
      }
    }
  });
  if (!m_picker.has_value()) {
    buildPlaces();
    loadTrash();
  }
  m_browser->jump(location);
}

void FilesWindow::registerDropTarget() {
  wl_surface* surface = m_window.wlSurface();
  DragAndDrop* dnd = m_app.loop().wayland().dragAndDrop();
  if (surface == nullptr || dnd == nullptr || surface == m_dropSurface) {
    return;
  }
  m_dropSurface = surface;
  dnd->setAcceptedTypes({uri::kUriListMime, "image/png", "text/plain;charset=utf-8", "text/plain"});
  dnd->setTarget(surface, {
      .enter =
          [this](const std::vector<std::string>& mimes) {
            m_dragHasUris = std::ranges::contains(mimes, std::string(uri::kUriListMime));
            return true;
          },
      .motion =
          [this](float x, float y) -> std::uint32_t {
            if (m_picker.has_value()) {
              return DragAndDrop::None;
            }
            m_window.dragOverSidebar(std::pair{x, y});
            const auto target = dragOver(x, y);
            if (!target.has_value() || (target->kind == FileBrowser::DropTarget::Kind::Place && !m_dragHasUris)) {
              return DragAndDrop::None; // a phone takes files only
            }
            // The drop reads its data after the release, when the keys may be up: keep what the cue showed.
            m_dragMods = m_app.loop().wayland().keyboardModifiers();
            const auto op = adminDropOp(*target, draggedPaths(), dropOp(*target, draggedPaths(), m_dragMods));
            if (!op.has_value()) {
              return DragAndDrop::None;
            }
            switch (*op) {
            case DropOp::Copy:
              return DragAndDrop::Copy;
            case DropOp::Link:
              return DragAndDrop::Ask;
            case DropOp::Move:
            case DropOp::Trash:
              return DragAndDrop::Move;
            }
            return DragAndDrop::None;
          },
      .leave =
          [this] {
            m_window.dragOverSidebar(std::nullopt);
            for (const auto& pane : m_panes) {
              if (pane != nullptr) {
                pane->dragLeave(true);
              }
            }
          },
      .drop =
          [this](float x, float y, std::uint32_t action, const std::string& mime, std::string data,
                 DropTarget::Done done) {
            const auto target = dragOver(x, y);
            if (target.has_value() && mime == uri::kUriListMime) {
              drop(*target, data, action, std::move(done));
            } else if (target.has_value() && target->kind == FileBrowser::DropTarget::Kind::Folder) {
              dropData(target->folder, mime, data, std::move(done));
            } else {
              done(false);
            }
            m_window.dragOverSidebar(std::nullopt);
            for (const auto& pane : m_panes) {
              if (pane != nullptr) {
                pane->dragEnded();
              }
            }
          },
  });
}

FilesWindow::DropOp FilesWindow::dropOp(const FileBrowser::DropTarget& target, const std::vector<fs::path>& sources,
                                        std::uint32_t modifiers) {
  if (target.kind == FileBrowser::DropTarget::Kind::Trash) {
    return DropOp::Trash;
  }
  if (target.kind == FileBrowser::DropTarget::Kind::Pin) {
    return DropOp::Copy; // the folder stays where it is
  }
  if (target.kind == FileBrowser::DropTarget::Kind::Place) {
    return DropOp::Copy; // a phone gets a copy
  }
  const std::uint32_t mods = modifiers & (KeyMod::Ctrl | KeyMod::Shift);
  if (mods == (KeyMod::Ctrl | KeyMod::Shift)) {
    return DropOp::Link;
  }
  if (mods == KeyMod::Ctrl) {
    return DropOp::Copy;
  }
  if (mods == KeyMod::Shift) {
    return DropOp::Move;
  }
  // Other apps' drags show their sources only on drop: copy is the safe guess until then.
  return !sources.empty() && sameDevice(sources.front(), target.folder) ? DropOp::Move : DropOp::Copy;
}

std::optional<FilesWindow::DropOp> FilesWindow::adminDropOp(const FileBrowser::DropTarget& target,
                                                             const std::vector<fs::path>& sources, DropOp op) const {
  // The drag source offers only Copy for these (startDrag); the cursor here shows the same.
  const bool fromAdmin = m_admin != nullptr && std::ranges::any_of(sources, [&](const fs::path& p) {
    return p.parent_path() == m_admin->dir();
  });
  if (fromAdmin) {
    return op == DropOp::Trash ? std::nullopt : std::optional(DropOp::Copy); // root's files get no Trash
  }
  if (target.kind == FileBrowser::DropTarget::Kind::Listing) {
    return op == DropOp::Link ? DropOp::Copy : op;
  }
  return op;
}

std::vector<fs::path> FilesWindow::dragOutOfArchive(const std::vector<fs::path>& dragged) {
  if (m_archive == nullptr || !ArchiveListing::isArchiveId(m_browser->listingId())) {
    return dragged;
  }
  std::vector<fs::path> inner;
  for (const fs::path& p : dragged) {
    if (auto in = m_archive->innerOf(p)) {
      inner.push_back(*in);
    }
  }
  if (inner.empty() || m_app.fileOps() == nullptr) {
    return dragged;
  }
  // Ark's drag-out: the items extract into a cache folder at drag start and the drag offers those files. A drop in
  // this window waits for the job; another app gets the paths at once (small items are there before the drop).
  std::error_code ec;
  if (m_dragExtract.has_value()) {
    fs::remove_all(m_dragExtract->dir, ec);
  }
  const std::string cache = xdg::cacheHome();
  const fs::path base = cache.empty() ? fs::path("/tmp/.cache") : fs::path(cache);
  const fs::path dir = base / "andromeda" / "files" / "drag-out" /
                       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  fs::create_directories(dir, ec);
  m_dragExtract = DragExtract{.dir = dir, .phase = DragExtract::Phase::Extracting, .waiting = {}};
  const fs::path archive = m_archive->archive();
  kLog.debug("drag out {} items from {} via {}", inner.size(),
             Private{archive.filename().string()}, dir.string());
  startJob(
      "extract", inner.size(),
      [&](FileOpsClient& ops, auto done) { ops.extract(archive, inner, dir, m_archivePassword, done); },
      [this, dir](const std::string& job) {
        m_renameDone[job] = [this, dir](const std::string& error) { finishDragExtract(dir, error.empty()); };
      },
      [this, dir] { finishDragExtract(dir, false); });
  std::vector<fs::path> out;
  for (const fs::path& in : inner) {
    out.push_back(dir / in.filename());
  }
  return out;
}

void FilesWindow::finishDragExtract(const fs::path& dir, bool ok) {
  if (!m_dragExtract.has_value() || m_dragExtract->dir != dir ||
      m_dragExtract->phase != DragExtract::Phase::Extracting) {
    return;
  }
  m_dragExtract->phase = ok ? DragExtract::Phase::Extracted : DragExtract::Phase::Failed;
  auto waiting = std::exchange(m_dragExtract->waiting, {});
  if (!ok) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    return;
  }
  for (auto& then : waiting) {
    then();
  }
}

void FilesWindow::drop(const FileBrowser::DropTarget& target, const std::string& uriList, std::uint32_t action,
                       DropReceipt done) {
  const std::vector<fs::path> sources = parseUriList(uriList);
  if (sources.empty()) {
    done(false);
    return;
  }
  if (m_dragExtract.has_value() && std::ranges::any_of(sources, [&](const fs::path& s) {
        return s.parent_path() == m_dragExtract->dir;
      })) {
    if (m_dragExtract->phase == DragExtract::Phase::Extracting) {
      kLog.debug("drop waits for the drag-out extract");
      m_dragExtract->waiting.push_back([this, target, uriList, action, done] { drop(target, uriList, action, done); });
      return;
    }
    if (m_dragExtract->phase == DragExtract::Phase::Failed) {
      kLog.debug("drop dropped: the drag-out extract failed");
      done(false);
      return;
    }
  }
  if (target.kind == FileBrowser::DropTarget::Kind::Pin) {
    if (done.take()) {
      kLog.debug("drop pins {} folders", sources.size());
      m_app.pins().put(sources, target.folder, target.after);
      m_app.refreshPlaces();
      done(true);
    }
    return;
  }
  if (target.kind == FileBrowser::DropTarget::Kind::Place && target.place.starts_with("phone:")) {
    kLog.debug("drop {} items onto {}", sources.size(), target.place);
    if (done.take()) sendToPhone(target.place.substr(6), sources, done);
    return;
  }
  // The negotiated action is what the cursor showed; recomputing with the now-known sources could turn Copy into Move.
  const auto adminOp = adminDropOp(target, sources,
                                   target.kind == FileBrowser::DropTarget::Kind::Trash ? DropOp::Trash
                                   : action == DragAndDrop::Move    ? DropOp::Move
                                   : action == DragAndDrop::Copy    ? DropOp::Copy
                                   : action == DragAndDrop::Ask     ? DropOp::Link
                                                                    : dropOp(target, sources, m_dragMods));
  if (!adminOp.has_value()) {
    done(false);
    return;
  }
  if (!done.take()) return;
  const DropOp op = *adminOp;
  if (target.kind == FileBrowser::DropTarget::Kind::Listing) {
    kLog.debug("drop {} items op {} into admin {}", sources.size(), static_cast<int>(op), target.folder.string());
    m_admin->transfer(sources, target.folder, op == DropOp::Move,
                      [done, action, op](const std::string& error) {
                        done(error.empty() && (action != DragAndDrop::Move || op == DropOp::Move));
                      });
    return;
  }
  kLog.debug("drop {} items op {} into {}", sources.size(), static_cast<int>(op),
             target.kind == FileBrowser::DropTarget::Kind::Trash ? std::string("trash") : target.folder.string());
  const auto settled = [done, action, op, sources](const FileOpsClient::Job* job) {
    if (job == nullptr || job->state != "done") return done(false);
    if (action == DragAndDrop::Move && op != DropOp::Trash) {
      return done(op == DropOp::Move && dropMoveProven(sources, job->moves));
    }
    done(true);
  };
  switch (op) {
  case DropOp::Trash:
    startJob("trash", sources.size(), [&](FileOpsClient& ops, auto reply) { ops.trash(sources, reply); }, {}, {}, settled);
    break;
  case DropOp::Move:
    startJob("move", sources.size(), [&](FileOpsClient& ops, auto reply) { ops.move(sources, target.folder, reply); }, {}, {}, settled);
    break;
  case DropOp::Copy:
    startJob("copy", sources.size(), [&](FileOpsClient& ops, auto reply) { ops.copy(sources, target.folder, reply); }, {}, {}, settled);
    break;
  case DropOp::Link:
    startJob("link", sources.size(), [&](FileOpsClient& ops, auto reply) { ops.link(sources, target.folder, reply); }, {}, {}, settled);
    break;
  }
}

void FilesWindow::quickLook(const fs::path& path, bool toggle, std::uint64_t previous) {
  SessionBus* bus = m_app.bus();
  if (bus == nullptr) {
    return;
  }
  if (m_quickLook == nullptr) {
    m_quickLook = std::make_unique<QuickLookClient>(*bus);
    // The preview's arrow keys walk our selection; we answer with the new item (FILES-UX 3.6).
    m_quickLook->setOnClosed([this] { m_previewOpen = false; });
    m_quickLook->setOnSelection([this](std::int32_t direction, std::uint64_t serial) {
      if (!m_previewOpen) {
        return;
      }
      m_browser->walk(direction);
      if (const auto next = m_browser->cursorPath()) {
        quickLook(*next, false, serial);
      }
    });
  }
  const std::string uri = uriFor(path);
  const auto position = m_browser->walkPosition(path);
  m_window.exportHandle([this, uri, toggle, position, previous, alive = std::weak_ptr<bool>(m_alive)](const std::string& handle) {
    if (alive.expired()) {
      return;
    }
    if (m_quickLook->show(uri, handle, toggle, position.index, position.total, previous)) {
      m_previewOpen = true;
      kLog.debug("quick look request {}", uri);
    }
  });
}

void FilesWindow::renameSelection() {
  const auto rows = m_browser->selectedRows();
  if (inTrash() || rows.empty()) {
    return;
  }
  if (rows.size() == 1) {
    m_browser->beginRename();
    return;
  }
  std::vector<BatchRenameItem> items;
  std::vector<fs::path> sources;
  for (const auto& row : rows) {
    sources.push_back(m_browser->pathOf(*row));
    items.push_back({.name = row->displayName(),
                     .modified = std::chrono::system_clock::time_point(
                         std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::nanoseconds(row->mtimeNs))),
                     .taken = row->contentType == "image/jpeg" || row->contentType == "image/tiff"
                                  ? readDateTaken(sources.back())
                                  : std::nullopt});
  }
  std::set<std::string> existing;
  for (const auto& row : m_browser->rows()) {
    existing.insert(row->displayName());
  }
  auto sheet = std::make_shared<BatchRenameSheet>(
      std::move(sources), std::move(items), std::move(existing),
      [this](std::vector<std::pair<fs::path, std::string>> pairs) {
        const std::size_t count = pairs.size();
        startJob("rename", count, [&](FileOpsClient& ops, auto done) { ops.renameMany(pairs, done); });
      },
      [this] { m_window.dismissSheet(); },
      [this] { m_window.requestRebuild(); });
  kLog.debug("batch rename {} items", rows.size());
  m_batchRename = sheet;
  m_window.presentSheet([sheet](float scale) { return sheet->build(scale); }, [this] { m_window.dismissSheet(); });
}

void FilesWindow::dropData(const fs::path& folder, const std::string& mime, const std::string& data, DropReceipt done) {
  if (!done.take()) return;
  saveData(folder, mime, data, false, [done = std::move(done)](bool ok) { done(ok); });
}

void FilesWindow::saveData(const fs::path& folder, const std::string& mime, const std::string& data, bool pasted,
                           std::function<void(bool)> done) {
  // Raw data from another app becomes a new file with a free name, then opens in rename (FILES-UX §2.3).
  const auto picture = std::ranges::find(kPictures, mime, &std::pair<std::string_view, std::string_view>::first);
  const bool image = picture != kPictures.end();
  const std::string stem = i18n::tr(!image ? "files.drop.text" : pasted ? "files.drop.pasted-image" : "files.drop.image");
  const std::string ext(image ? picture->second : ".txt");
  // The name probe and the write block under disk load: they run on the file-op thread.
  auto name = std::make_shared<std::string>();
  andromeda::runFileOpAsync(
      [folder, data, stem, ext, name] {
        std::error_code ec;
        *name = stem + ext;
        for (int n = 2; fs::exists(folder / *name, ec); ++n) {
          *name = std::format("{} {}{}", stem, n, ext);
        }
        FILE* out = std::fopen((folder / *name).c_str(), "wbx");
        const bool written = out != nullptr && std::fwrite(data.data(), 1, data.size(), out) == data.size();
        const bool closed = out != nullptr && std::fclose(out) == 0;
        // The other app may drop its own copy once told, so the data is on the disk first.
        if (written && closed && andromeda::syncPublishedPath(folder / *name) && andromeda::syncPublishedPath(folder)) {
          return true;
        }
        if (out != nullptr) {
          fs::remove(folder / *name, ec); // ours (wbx made it): a short write leaves no half file behind
        }
        return false;
      },
      [this, alive = std::weak_ptr<bool>(m_alive), folder, image, pasted, name, done = std::move(done)](bool ok) {
        if (done) {
          done(ok);
        }
        if (alive.expired()) {
          return;
        }
        if (!ok) {
          showToast(i18n::tr(!image ? "files.drop.save-failed-text" : pasted ? "files.drop.paste-failed-image" : "files.drop.save-failed-image"), false);
          return;
        }
        kLog.debug("{} data {}", pasted ? "pasted" : "dropped", (folder / *name).string());
        if (folder == location()) {
          m_browser->renameWhenListed(*name);
        }
      });
}

void FilesWindow::newFolder() {
  if (isPicker()) {
    if (canCreatePickerFolder()) {
      askPickerFolder(location());
    }
    return;
  }
  if (AdminView* admin = adminHere()) {
    admin->newFolder([this](const fs::path& made) { m_browser->renameWhenListed(made.string()); });
    return;
  }
  if (!inFolder()) {
    return;
  }
  // The name is free when picked; the daemon never replaces what takes it before it creates the folder.
  const auto name = std::make_shared<std::string>(i18n::tr("files.window.new-folder"));
  andromeda::runFileOpAsync(
      [folder = location(), numbered = numberedName(i18n::tr("files.window.new-folder-numbered", "n", "{n}")), name] {
        *name = freeName(folder, std::move(*name), numbered);
        return true;
      },
      [this, alive = std::weak_ptr<bool>(m_alive), folder = location(), name](bool) {
        if (alive.expired()) {
          return;
        }
        startJob("create", 1, [&](FileOpsClient& ops, auto done) { ops.newFolder(folder, *name, done); },
                 [this, folder, name](const std::string&) {
                   if (folder == location()) {
                     m_browser->renameWhenListed(*name);
                   }
                 });
      });
}

std::vector<fs::path> FilesWindow::templates() {
  // XDG_TEMPLATES_DIR (~/Templates): each regular file is a "New Document" kind (GNOME, KDE, Windows ShellNew).
  std::vector<fs::path> out;
  const char* dir = g_get_user_special_dir(G_USER_DIRECTORY_TEMPLATES);
  std::error_code ec;
  if (dir == nullptr || fs::path(dir) == fs::path(g_get_home_dir())) {
    return out;
  }
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (entry.is_regular_file(ec) && !entry.path().filename().string().starts_with('.')) {
      out.push_back(entry.path());
    }
  }
  std::ranges::sort(out);
  return out;
}

void FilesWindow::newFromTemplate(const fs::path& file) {
  if (!inFolder()) {
    return;
  }
  // "Report.odt" -> "Report.odt", "Report 2.odt", … ; a small file, copied here so the name is known for the rename.
  createFile(
      "new from template", file.filename().string(),
      [stem = file.stem().string(), ext = file.extension().string()](int n) { return std::format("{} {}{}", stem, n, ext); },
      [file](const fs::path& path) {
        std::error_code error;
        fs::copy_file(file, path, error);
        return error;
      }
  );
}

void FilesWindow::newEmptyFile() {
  if (!inFolder()) {
    return;
  }
  // Translated here, on the loop; the number goes in where the name is picked.
  createFile(
      "new file", i18n::tr("files.window.new-file"),
      numberedName(i18n::tr("files.window.new-file-numbered", "n", "{n}")),
      [](const fs::path& path) {
        // "x": a file that took the name since is never emptied.
        FILE* out = std::fopen(path.c_str(), "wbxe");
        if (out == nullptr) {
          return std::error_code(errno, std::generic_category());
        }
        (void)std::fclose(out);
        return std::error_code{};
      }
  );
}

void FilesWindow::createFile(std::string_view done, std::string first, std::function<std::string(int)> numbered,
                             std::function<std::error_code(const fs::path&)> make) {
  const auto name = std::make_shared<std::string>(std::move(first));
  const auto error = std::make_shared<std::error_code>();
  andromeda::runFileOpAsync(
      [folder = location(), numbered = std::move(numbered), make = std::move(make), name, error] {
        *name = freeName(folder, std::move(*name), numbered);
        *error = make(folder / *name);
        return !*error;
      },
      [this, alive = std::weak_ptr<bool>(m_alive), folder = location(), done, name, error](bool ok) {
        if (alive.expired()) {
          return;
        }
        if (!ok) {
          showToast(i18n::tr("files.window.create-failed", "name", *name, "error", error->message()), false);
          return;
        }
        kLog.debug("{} {}", done, Private{*name});
        if (folder == location()) {
          m_browser->renameWhenListed(*name);
        }
      }
  );
}

void FilesWindow::addDetails(float width) {
  if (m_details == nullptr) {
    // In the Open dialog the pane only previews: its footer opens, and Open With and Share would leave the dialog.
    m_details = std::make_unique<DetailsPane>(
        &m_app.thumbnails(),
        m_picker.has_value() ? DetailsPane::Actions{.open = {}, .openWith = {}, .share = {},
                                                    .changed = [this] { m_window.invalidate(); }}
                             : DetailsPane::Actions{
                                   .open = [this] { openSelection(); },
                                   .openWith = [this] { openWith(); },
                                   .share = [this](float x, float y) { showShareMenu(x, y); },
                                   .openWithMenu = [this](const fs::path& file, float x, float y) {
                                     showAlwaysOpenWithMenu(file, x, y, {});
                                   },
                                   .changed = [this] { m_window.invalidate(); },
                               });
  }
  const float s = m_window.uiScale();
  auto pane = m_details->build(s);
  if (!m_detailsFits) {
    pane->setFill(colorSpecFromRole(ColorRole::Popover));
  }
  m_stack->setDetails(std::move(pane), std::min(DetailsPane::kPaneWidth * s, width), !m_detailsFits);
  m_details->update(location(), selectedPaths(), m_browser->showHidden());
}

void FilesWindow::addTerminal(Renderer& renderer, float width, float height) {
  const float s = m_window.uiScale();
  // The file view keeps at least kTerminalMinView logical px above the pane.
  auto pane = m_terminal->build(renderer, s, width, height / s - kTerminalMinView);
  m_stack->setTerminal(std::move(pane), m_terminal->height() * s);
}

// The panes at the share their motion shows.
void FilesWindow::showPanes() {
  if (m_stack != nullptr) {
    m_stack->show(m_detailsMix, m_terminalMix, m_splitAway);
    for (std::size_t slot = 0; slot < m_panes.size(); ++slot) {
      if (FileBrowser* pane = paneIn(slot); pane != nullptr) {
        const FilePanes::Shown shown = m_filePanes->shown(slot);
        pane->showSlide(shown.width, shown.split);
      }
    }
    // E2E: where the divider is, as the browser's DESK_FILES_GEOMETRY lines.
    static const bool geometry = std::getenv("DESK_FILES_GEOMETRY") != nullptr;
    if (geometry && m_panes[1] != nullptr && m_splitAway == 0.0F) {
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(m_filePanes, x, y);
      std::string line = std::format("geometry split {:.0f} {:.0f}", x + m_filePanes->shown(0).width, y + m_filePanes->height() / 2.0F);
      if (line != m_splitGeometry) {
        kLog.debug("{}", line);
        m_splitGeometry = std::move(line);
      }
    }
  }
}

void FilesWindow::syncPaneButtons() {
  if (const auto live = m_detailsButton.lock(); live && *live) {
    (*live)->setCustomPalette(switchPalette(detailsShown()));
  }
  if (const auto live = m_terminalButton.lock(); live && *live) {
    (*live)->setCustomPalette(switchPalette(m_terminalOpen));
  }
}

// Rebuilds the header's buttons; a search the user types in keeps the keys.
void FilesWindow::refreshHeader() {
  const bool searching = m_browser->searchArea() != nullptr && m_window.input().focusedArea() == m_browser->searchArea();
  m_window.rebuildHeaderAccessory();
  if (searching && m_browser->searchArea() != nullptr) {
    m_window.input().setFocus(m_browser->searchArea());
  }
}

// Part of the scene is about to go: the keys go back to the window.
void FilesWindow::releaseFocus(const Node* part) {
  for (const Node* node = part != nullptr ? m_window.input().focusedArea() : nullptr; node != nullptr; node = node->parent()) {
    if (node == part) {
      m_window.input().setFocus(nullptr);
      return;
    }
  }
}

std::unique_ptr<Node> FilesWindow::buildContent(Renderer& renderer, float width, float height) {
  m_stack = nullptr;
  m_pickerPrimary = nullptr; // the old footer goes with this rebuild
  m_pickerNote = nullptr;
  m_pickerDestination = nullptr;
  m_pickerName = nullptr;
  if (m_closingPane.has_value() && m_splitAnim == 0) { // it has left; the scene with its nodes goes when this returns
    m_git.erase(m_closingPane->pane.get());
    DeferredCall::callLater([gone = std::shared_ptr<FileBrowser>(std::move(m_closingPane->pane))] {});
    m_closingPane.reset();
    m_splitAway = 1.0F;
  }
  registerDropTarget();
  const float s = m_window.uiScale();
  for (FileBrowser* pane : browsers()) {
    pane->setScale(s);
  }
  auto content = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
  measureDetails(width);
  syncPaneButtons(); // the header was built with the old fit
  const bool showDetails = detailsShown();
  if (canShowDetails()) {
    kLog.debug("details pane {} mode {} preference {}", showDetails ? "on" : "off",
               !showDetails ? "hidden" : m_detailsFits ? "docked" : "overlay", m_detailsOpen);
  }
  if (!m_detailsMeasured) {
    m_detailsMix = m_detailsTarget = showDetails ? 1.0F : 0.0F;
    m_detailsMeasured = true;
  } else if (m_detailsTarget != (showDetails ? 1.0F : 0.0F)) {
    animateDetails(showDetails ? 1.0F : 0.0F);
  }
  m_stack = static_cast<PaneStack*>(content->addChild(buildPanes()));
  if (canShowDetails() && (showDetails || m_detailsMix > 0.0F)) {
    addDetails(width);
  } else if (m_details != nullptr) {
    m_details->detach();
  }
  m_stack->dockDetails(showDetails);
  if ((m_terminalOpen || m_terminalAnim != 0) && m_terminal != nullptr && !m_picker.has_value()) {
    addTerminal(renderer, width, height);
  } else if (m_terminal != nullptr) {
    m_terminal->detach();
  }
  m_stack->dockTerminal(m_terminalOpen);
  if (m_terminalRetired != nullptr) {
    // After this build is in the scene: the old scene's focus loss still calls into the retired pane.
    DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
      if (!alive.expired()) {
        m_terminalRetired.reset();
      }
    });
  }
  if (m_picker.has_value()) {
    content->addChild(ui::separator({}));
    content->addChild(buildPickerFooter(renderer, s, width));
    m_toast.detach();
  } else {
    m_toast.attach(*content, renderer, s, width, height);
  }
  return content;
}

FilesWindow::~FilesWindow() {
  if (m_dropSurface != nullptr) {
    if (DragAndDrop* dnd = m_app.loop().wayland().dragAndDrop()) {
      dnd->clearTarget(m_dropSurface);
    }
  }
  // Files quits (a window that closes hands its jobs over): nobody is left to answer a conflict, which would hang the
  // job in the daemon.
  if (FileOpsClient* ops = m_app.fileOps()) {
    for (const std::string& job : m_jobs) {
      ops->cancel(job);
    }
  }
}

std::set<std::string> FilesWindow::takeJobs() {
  auto jobs = std::exchange(m_jobs, {});
  closeConflict();
  m_conflictClosed.clear();
  return jobs;
}

void FilesWindow::adoptJobs(const std::set<std::string>& jobs) {
  FileOpsClient* ops = m_app.fileOps();
  for (const std::string& path : jobs) {
    m_jobs.insert(path);
    if (const FileOpsClient::Job* job = ops != nullptr ? ops->job(path) : nullptr) {
      onJobChanged(*job);
    }
  }
}

float FilesWindow::scale() const noexcept { return m_window.uiScale(); }

bool FilesWindow::canBack() const noexcept { return m_browser->canBack(); }
bool FilesWindow::canForward() const noexcept { return m_browser->canForward(); }
bool FilesWindow::inTrash() const noexcept { return m_browser->listingId() == "trash"; }
bool FilesWindow::inFolder() const { return m_browser->listingId().empty() && !location().empty(); }

bool FilesWindow::canAddHere() const { return inFolder() || adminHere() != nullptr; }
const fs::path& FilesWindow::location() const noexcept { return m_browser->location(); }
bool FilesWindow::hasSelection() const noexcept { return m_browser->selectionCount() > 0; }

// The inputs of the command bar: it rebuilds only when one of them changes.
std::uint32_t FilesWindow::commandBarKey() const {
  const CommandTable& commands = m_app.commands();
  std::uint32_t key = 0;
  std::uint32_t bit = 1;
  for (const char* id : {"edit.paste", "edit.copy", "file.rename", "edit.trash", "file.restore", "edit.delete", "edit.undo",
                         "edit.redo"}) {
    key |= commands.isEnabled(id) ? bit : 0;
    bit <<= 1;
  }
  key |= (m_app.clipboard().paths.empty() ? 0U : bit) | (m_browser->barNarrow() ? bit << 1 : 0U);
  return key ^ (static_cast<std::uint32_t>(m_app.clipboard().paths.size()) << 12);
}

void FilesWindow::refreshCommandBar() {
  if (!m_picker && m_browser != nullptr && commandBarKey() != m_commandBarKey) {
    m_browser->refreshBarActions();
  }
}

// Concept B (.agent/scratch/design-files-selbar): labelled commands for the selection, Paste while the clipboard
// holds files, Undo and Redo last. Below the narrow width the labels fold into tooltips; Paste keeps its label.
void FilesWindow::fillCommandBar(Flex& row, float s) {
  m_commandBarKey = commandBarKey();
  const CommandTable& commands = m_app.commands();
  const bool narrow = m_browser->barNarrow();
  const auto button = [&](std::string id, const char* glyph, std::string label, ButtonVariant variant, bool danger,
                          bool showLabel) {
    std::optional<Button::ButtonPalette> palette;
    if (danger) {
      Button::ButtonPalette p = Button::defaultPalette(ButtonVariant::Ghost);
      p.normal.label = p.hover.label = p.pressed.label = colorSpecFromRole(ColorRole::DangerText);
      palette = p;
    }
    const float h = Tokens::sizeControlM * s;
    row.addChild(ui::button({
        .text = showLabel ? std::optional<std::string>(label) : std::nullopt,
        .glyph = std::string(glyph),
        .fontSize = Style::fontSizeCaption * s,
        .glyphSize = Tokens::sizeSymbol * s,
        .enabled = commands.isEnabled(id),
        .variant = variant,
        .customPalette = palette,
        .tooltip = label,
        .paddingH = showLabel ? std::optional<float>(Tokens::spaceP8 * s) : std::nullopt,
        .radius = Style::scaledRadius(Tokens::radiusR8, s),
        .width = showLabel ? std::nullopt : std::optional<float>(h),
        .height = h,
        // The bar rebuilds after a command runs: the click returns before its button goes.
        .onClick = [this, id = std::move(id)] {
          DeferredCall::callLater([this, id, alive = std::weak_ptr<bool>(m_alive)] {
            if (!alive.expired()) {
              m_app.commands().run(id);
            }
          });
        },
    }));
  };
  const std::size_t clip = m_app.clipboard().paths.size();
  if (commands.isEnabled("edit.paste") && clip > 0) {
    button("edit.paste", "clipboard", i18n::trp("files.toolbar.paste", static_cast<long>(clip)),
           ButtonVariant::Primary, false, true);
  }
  if (m_browser->selectionCount() > 0) {
    if (inTrash()) {
      button("file.restore", "restore", i18n::tr("files.toolbar.put-back"), ButtonVariant::Ghost, false, !narrow);
      button("edit.delete", "trash-x", i18n::tr("files.toolbar.delete-now"), ButtonVariant::Ghost, true, !narrow);
    } else {
      if (m_browser->selectionCount() == 1) {
        button("file.rename", "pencil", i18n::tr("files.toolbar.rename"), ButtonVariant::Ghost, false, !narrow);
      }
      button("edit.copy", "copy", i18n::tr("desk.edit.copy"), ButtonVariant::Ghost, false, !narrow);
      button("edit.cut", "scissors", i18n::tr("desk.edit.cut"), ButtonVariant::Ghost, false, !narrow);
      Button* share = nullptr;
      const float h = Tokens::sizeControlM * s;
      row.addChild(ui::button({
          .out = &share,
          .text = narrow ? std::nullopt : std::optional<std::string>(i18n::tr("files.window.share")),
          .glyph = std::string("share"),
          .fontSize = Style::fontSizeCaption * s,
          .glyphSize = Tokens::sizeSymbol * s,
          .variant = ButtonVariant::Ghost,
          .tooltip = i18n::tr("files.window.share"),
          .paddingH = narrow ? std::nullopt : std::optional<float>(Tokens::spaceP8 * s),
          .radius = Style::scaledRadius(Tokens::radiusR8, s),
          .width = narrow ? std::optional<float>(h) : std::nullopt,
          .height = h,
      }));
      share->setOnClick([this, share] {
        float x = 0.0F;
        float y = 0.0F;
        Node::mapToScene(share, 0.0F, 0.0F, x, y); // the menu opens over the bar, above the button
        showShareMenu(x, y);
      });
      button("edit.trash", "trash", i18n::tr(adminHere() != nullptr ? "files.toolbar.delete-admin" : "files.toolbar.trash"), ButtonVariant::Ghost, true, !narrow);
    }
  }
  row.addChild(ui::box({.width = Tokens::spaceP8 * s, .height = Tokens::spaceP8 * s}));
  button("edit.undo", "arrow-back-up", i18n::tr("files.toolbar.undo"), ButtonVariant::Ghost, false, false);
  button("edit.redo", "arrow-forward-up", i18n::tr("files.toolbar.redo"), ButtonVariant::Ghost, false, false);
}

void FilesWindow::onBrowserChanged() {
  refreshCommandBar();
  lookForImport();
  if (isPicker()) {
    syncPickerDirectory();
  }
  if (AdminView::isAdminListing(m_browser->listingId()) || (m_admin != nullptr && m_admin->serving())) {
    DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
      if (!alive.expired()) {
        syncAdmin();
      }
    });
  }
  if (m_picker) {
    updatePickerFooter();
  }
  if (!m_picker) {
    m_window.setTitle(m_browser->title());
  }
  m_window.refreshNavigation();
  refreshSplitStatus();
  syncGit();
  rememberPlace();
  placeUsed();
  if (std::exchange(m_sizesFor, location()) != location()) {
    m_app.folderSizes().restart();
  }
  if (m_terminalOpen && m_terminal != nullptr && m_browser->listingId().empty()) {
    m_terminal->followFolder(location());
  }
  // A pane's location change clears its marks; selection changes keep them.
  if (m_compareOn && (m_panes[1] == nullptr || m_comparedDirs != std::pair{m_panes[0]->location(), m_panes[1]->location()})) {
    refreshCompare();
  }
  followSelection();
  if (m_details != nullptr && m_stack != nullptr && m_stack->details() != nullptr) {
    m_details->update(location(), selectedPaths(), m_browser->showHidden());
    m_window.invalidate();
  }
}

void FilesWindow::rememberPlace() {
  // A plain launch reopens the last place (folder, This PC, Recents or Starred); other listings fall back to home.
  // Of a split view: the left pane's, as the right one comes back on its own. With no tabs to come back, the active one's.
  const FileBrowser& first = m_panes[1] != nullptr && m_app.settings().restoreTabs ? *m_panes[0] : *m_browser;
  const std::string& id = first.listingId();
  std::string place = id.empty() ? first.location().string() : id;
  if (m_photos || m_picker.has_value() || (!id.empty() && id != "recents" && id != "starred" && id != "this-pc")
      || place.empty()) {
    return;
  }
  if (m_app.state().get<std::string>("/files/last_place", "") != place) {
    m_app.state().set("/files/last_place", std::move(place));
  }
  // Open tabs come back too (Finder, Dolphin): their folders, Back and Forward history, and the current one.
  const auto paths = [](const std::vector<fs::path>& folders) {
    nlohmann::json out = nlohmann::json::array();
    for (const fs::path& folder : folders) {
      out.push_back(folder.string());
    }
    return out;
  };
  const auto tabsOf = [&](const FileBrowser& pane) {
    nlohmann::json tabs = nlohmann::json::array();
    for (const FileBrowser::SavedTab& tab : pane.savedTabs()) {
      tabs.push_back({{"folder", tab.folder.string()}, {"back", paths(tab.back)}, {"forward", paths(tab.forward)}});
    }
    return nlohmann::json{{"tabs", tabs}, {"current", pane.currentTab()}};
  };
  nlohmann::json saved = tabsOf(first);
  if (m_panes[1] != nullptr) {
    saved["split"] = tabsOf(*m_panes[1]);
    saved["split_active"] = m_activePane == 1;
  }
  if (m_app.state().get<nlohmann::json>("/files/tabs", nlohmann::json{}) != saved) {
    m_app.state().set("/files/tabs", saved);
  }
}

void FilesWindow::restoreTabs(const nlohmann::json& saved) {
  if (!saved.is_object()) {
    return;
  }
  restoreTabs(*m_browser, saved);
  const auto split = saved.find("split");
  if (split == saved.end() || !split->is_object() || m_panes[1] != nullptr || isPicker()) {
    return;
  }
  // Before the first frame: the window is built with both panes in place.
  makePane(1);
  m_panes[1]->jump(m_browser->location());
  m_panes[1]->fallBackTo(g_get_home_dir()); // the window's folder may still be unchecked
  restoreTabs(*m_panes[1], *split);
  buildPlaces();
  m_splitAway = 0.0F;
  kLog.debug("split view restored");
  if (saved.value("split_active", false)) {
    setActivePane(1);
  } else {
    m_panes[0]->setCrumbAccent(true);
    rememberPlace(); // the first pane's own changes saved it without a split
  }
}

void FilesWindow::restoreTabs(FileBrowser& pane, const nlohmann::json& saved) {
  const auto paths = [](const nlohmann::json& list) {
    std::vector<fs::path> out;
    if (list.is_array()) {
      for (const auto& p : list) {
        if (p.is_string() && p.get<std::string>().starts_with('/')) {
          out.emplace_back(p.get<std::string>());
        }
      }
    }
    return out;
  };
  std::vector<FileBrowser::SavedTab> tabs;
  if (const auto it = saved.find("tabs"); it != saved.end() && it->is_array()) {
    for (const auto& t : *it) {
      if (t.is_object()) {
        tabs.push_back({.folder = t.value("folder", std::string()),
                        .back = paths(t.value("back", nlohmann::json())),
                        .forward = paths(t.value("forward", nlohmann::json()))});
      }
    }
  } else if (const auto old = saved.find("folders"); old != saved.end() && old->is_array()) {
    for (const auto& f : *old) { // saved before history was kept: folders only
      tabs.push_back({.folder = f.is_string() ? f.get<std::string>() : std::string(), .back = {}, .forward = {}});
    }
  }
  if (!tabs.empty()) {
    pane.restoreTabs(tabs, saved.value("current", std::size_t{0}));
  }
}

void FilesWindow::reopenPlace(const std::string& place) {
  if (place == "recents") {
    goRecents();
  } else if (place == "starred") {
    goStarred();
  } else if (place == "this-pc") {
    goThisPc();
  }
}

void FilesWindow::fallBackTo(const fs::path& dir) { m_browser->fallBackTo(dir); }

// What a content area this wide leaves the files beside the pane.
void FilesWindow::measureDetails(float width) {
  const float s = m_window.uiScale();
  const float files = width - DetailsPane::kPaneWidth * s;
  m_detailsFits = files >= Tokens::componentFilesDetailsMinBrowseWidth * s;
  const float panes = m_panes[1] != nullptr ? 2.0F : 1.0F;
  if (std::exchange(m_detailsAuto, files >= Tokens::componentFilesDetailsAutoBrowseWidth * s * panes)
      != m_detailsAuto) {
    m_detailsAsked = false; // it was asked for in the other room
  }
}

void FilesWindow::toggleDetails() {
  const bool show = !detailsShown();
  // Where a selection opens the pane, this is the preference; elsewhere, and with nothing selected, only a look.
  if (m_detailsAuto && (show || m_detailsPicked) && m_detailsOpen != show) {
    m_detailsOpen = show;
    m_app.changeSettings([this](FilesSettings& settings) {
      (m_picker.has_value() ? settings.pickerDetails : settings.details) = m_detailsOpen;
    });
  }
  m_detailsAsked = false;
  m_detailsAsked = show && !detailsShown();
  syncDetails();
}

// The pane comes with a selection and goes with it. It changes the files' room, so it waits until a second click would
// no longer be a double-click: that click still finds its item where it was. A new folder changes what lies there
// anyway.
void FilesWindow::followSelection() {
  const bool moved = std::exchange(m_detailsFolder, location()) != location();
  if (m_browser->selectionPicked() == m_detailsPicked) {
    m_detailsTimer.stop();
    return;
  }
  if (moved) {
    settleSelection(true);
    return;
  }
  // Another item starts the wait again; a listing that only refreshes does not.
  auto cursor = m_browser->cursorPath();
  if (!m_detailsTimer.active() || std::exchange(m_detailsCursor, cursor) != cursor) {
    m_detailsCursor = std::move(cursor);
    m_detailsTimer.start(kDoubleClick, [this] { settleSelection(false); });
  }
}

void FilesWindow::settleSelection(bool now) {
  m_detailsTimer.stop();
  // A held item, a drag and a selection box need the files to stay where they are.
  if (!now && (m_window.input().pointerCaptured() || !m_browser->draggedPaths().empty())) {
    m_detailsTimer.start(kDoubleClick, [this] { settleSelection(false); });
    return;
  }
  const bool wasShown = detailsShown();
  m_detailsPicked = m_browser->selectionPicked();
  if (m_stack != nullptr && detailsShown() != wasShown) {
    syncDetails();
  }
}

bool FilesWindow::detailsPreference(const FilesSettings& settings) const {
  return m_picker.has_value() ? settings.pickerDetails : settings.details;
}

void FilesWindow::applySettings(const FilesSettings& before) {
  const bool preference = detailsPreference(m_app.settings());
  if (preference == detailsPreference(before)) {
    return;
  }
  const bool wasShown = detailsShown();
  m_detailsOpen = preference;
  m_detailsAsked = m_detailsAsked && preference;
  // Before the first build there is no pane to move: the build reads m_detailsOpen.
  if (m_stack != nullptr && detailsShown() != wasShown) {
    syncDetails();
  }
}

// Slides the details pane to what detailsShown() says.
void FilesWindow::syncDetails() {
  const bool show = detailsShown();
  syncPaneButtons();
  kLog.debug("details pane {} mode {} preference {}", show ? "on" : "off",
             !show ? "hidden" : m_detailsFits ? "docked" : "overlay", m_detailsOpen);
  if (m_stack != nullptr && m_detailsFits && m_stack->detailsDocked() != show) {
    beginPaneSlide();
    m_browser->keepCursorInView(); // fewer columns push the item that was just clicked down
  }
  if (show) {
    m_window.updateInPlace([this](Renderer& /*renderer*/) {
      if (m_stack->details() == nullptr) {
        addDetails(m_window.contentSize().first);
      }
    });
  } else if (m_stack != nullptr) {
    releaseFocus(m_stack->details());
  }
  if (m_stack != nullptr) {
    m_stack->dockDetails(show);
  }
  m_hoverStale = true;
  animateDetails(show ? 1.0F : 0.0F);
  m_browser->focusRename();
}

void FilesWindow::animateDetails(float target) {
  m_detailsTarget = target;
  m_detailsAnim = m_window.animations().drive(
      m_detailsAnim, m_detailsMix, target, paneSpring(),
      [this](float v) {
        m_detailsMix = std::clamp(v, 0.0F, 1.0F);
        showPanes();
        m_window.invalidate();
      },
      [this] {
        m_detailsAnim = 0;
        // Out of the animation tick: the pane's own animations go with its nodes.
        DeferredCall::callLaterIfAlive(m_alive, [this] {
          if (m_detailsTarget == 0.0F && m_detailsAnim == 0) {
            m_window.updateInPlace([this](Renderer& /*renderer*/) {
              const auto closed = m_stack->takeDetails();
              if (closed != nullptr) {
                m_window.input().forgetDetached(); // while the closed pane still lives
                m_details->detach();
              }
            });
          }
        });
      },
      nullptr);
}

void FilesWindow::searchAnswered(const fs::path& folder, const std::string& text,
                                 const std::vector<std::shared_ptr<const FileInfo>>& rows) {
  for (FileBrowser* pane : browsers()) {
    pane->setSearchResults(folder, text, rows);
  }
}

void FilesWindow::makePane(std::size_t index) {
  FileBrowser::Host host = m_host;
  // A press in the other pane makes it active before the press acts (menu, drag, open use the active pane). The
  // pane finds its slot by address: closing the left pane moves the right one to slot 0.
  auto self = std::make_shared<FileBrowser*>(nullptr);
  if (!m_picker.has_value() && IndexSearch::available()) {
    host.search = [this, self](const fs::path& folder, const std::string& text, std::string_view kind) {
      m_app.search(self.get(), folder, text, kind);
    };
  }
  host.emptyPage = [this](const fs::path& folder, bool failed) { return androidEmptyPage(folder, failed); };
  host.viewFor = [](const fs::path& folder) -> std::optional<FileBrowserViewState> {
    return view_store::forFolder(folder);
  };
  host.viewSaved = [this](const fs::path& folder, const FileBrowserViewState& view) {
    if (m_photos) {
      return; // the Gallery of Photos is not the folder's view in Files
    }
    view_store::write(folder, view_store::encode(view));
    kLog.debug("view saved {} {}", folder.string(), view_store::encode(view));
  };
  if (m_picker) {
    // Keep the breadcrumb row, not Files’ selection, sharing or undo actions.
    host.barActions = {};
  } else {
    host.viewOptions = [this](const Node* anchor) { openViewOptions(anchor); };
  }
  host.tagOf = [this](const fs::path& path) -> std::optional<std::pair<int, std::string>> {
    // Groups of tags sort by name (rank 0 for all); the walk covers home only.
    const auto& tags = m_app.tags().tagsOf(path);
    return tags.empty() ? std::nullopt : std::optional(std::pair{0, tags.front()});
  };
  host.starred = [this](const fs::path& path) { return m_app.starred().contains(path); };
  host.copyPath = [this](const fs::path& path) { copyPaths({path}); };
  if (!m_picker) {
    host.folderSize = [this](const fs::path& folder, std::int64_t mtimeNs) {
      return m_app.settings().folderSizes ? m_app.folderSizes().text(folder, mtimeNs) : std::string();
    };
    host.listLayoutChanged = [this](const ListColumnLayout& layout) { m_app.setListLayout(layout); };
  }
  if (headerPath()) {
    host.openInEntry = [this](const fs::path&, std::int32_t firstId) { return openInEntry(firstId); };
    host.openIn = [this](const fs::path& dir, std::int32_t choice) { openIn(dir, static_cast<OpenIn>(choice)); };
    host.tabToWindow = [this](const FileBrowser::SavedTab& tab) {
      m_app.openWindow(tab.folder).m_browser->restoreTabs({tab}, 0); // its history goes with it
    };
  }
  if (m_photos) {
    host.leaveGallery = [this] { return m_photosPage->leaveGallery(); };
  }
  host.phoneName = [this] {
    const auto device = galleryPhone();
    return device ? device->name : std::string();
  };
  host.galleryAction = [this](std::string_view action, float x, float y) { galleryAction(action, x, y); };
  host.galleryPlayVideo = [this](const fs::path& video, bool sound, std::array<float, 4> rect) {
    if (m_galleryVideo == nullptr) {
      m_galleryVideo = std::make_unique<GalleryVideo>(
          m_app.loop(), m_app.loop().wayland(), m_window.shownTimers(),
          GalleryVideo::Callbacks{
              .parent = [this] { return m_window.wlSurface(); },
              .redraw = [this] { m_window.invalidate(); },
              .progress = [this](bool playing, float progress, const std::string& time) {
                m_browser->galleryVideoProgress(playing, progress, time);
              },
              .ended = [this] { m_browser->galleryVideoEnded(); },
          });
    }
    m_galleryVideo->play(video, sound, rect);
  };
  host.galleryPlaceVideo = [this](std::array<float, 4> rect) {
    if (m_galleryVideo != nullptr) {
      m_galleryVideo->place(rect);
    }
  };
  host.galleryToggleVideo = [this] {
    if (m_galleryVideo != nullptr) {
      m_galleryVideo->toggle();
    }
  };
  host.galleryStopVideo = [this] {
    if (m_galleryVideo != nullptr) {
      m_galleryVideo->stop();
    }
  };
  host.galleryMotionVideo = [](const fs::path& photo, std::function<void(fs::path)> done) {
    BlockingPool::instance().run(photo, [photo, done = std::move(done)]() mutable {
      fs::path video = cutMotionVideo(photo);
      DeferredCall::callLater([done = std::move(done), video = std::move(video)]() mutable { done(std::move(video)); });
    });
  };
  host.galleryInfo = [this](const fs::path& path, int mapW, int mapH, std::function<void(FileGallery::PhotoInfo)> done) {
    BlockingPool::instance().run(path, [path, mapW, mapH, scale = m_window.uiScale(), tags = m_app.tags().tagsOf(path),
                 done = std::move(done)]() mutable {
      auto info = readPhotoInfo(path, mapW, mapH, scale, tags);
      DeferredCall::callLater([done = std::move(done), info = std::move(info)]() mutable { done(std::move(info)); });
    });
  };
  host.galleryEditable = [this](const fs::path& photo) { return canEditPhoto(photo); };
  host.galleryEdit = [this, self](const std::shared_ptr<PhotoEditor::Session>& session, PhotoEditor::Ask ask) {
    if (*self != nullptr) {
      photoEditAsks(**self, session, ask);
    }
  };
  host.contextMenu = [this](std::vector<ContextMenuControlEntry> entries, float x, float y,
                            std::function<void(std::int32_t)> activated) {
    m_window.openContextMenu(std::move(entries), x, y, std::move(activated));
  };
  host.buttonMenu = [this](std::vector<ContextMenuControlEntry> entries, float x, float y,
                           std::function<void(std::int32_t)> activated) {
    m_window.openContextMenu(std::move(entries), x, y, std::move(activated), AppWindow::ContextMenuOrigin::PopupButton);
  };
  host.searchMode = [this, self](bool on) {
    if (*self == m_browser) {
      m_window.setHeaderSearchMode(on);
    }
  };
  host.pressed = [this, self] {
    if (m_panes[1] != nullptr && *self != m_browser) {
      setActivePane(*self == m_panes[0].get() ? 0 : 1);
    }
  };
  m_panes[index] = std::make_unique<FileBrowser>(m_app.watcher(), m_window.animations(), std::move(host),
                                                 FileBrowser::Options{.scale = m_window.uiScale(), .thumbnails = &m_app.thumbnails()});
  *self = m_panes[index].get();
  if (m_picker) {
    (*self)->setPathBarAbove(true);
  }
  (*self)->setPathInHeader(headerPath());
  if (!m_picker) {
    (*self)->setListLayout(m_app.listLayout());
  }
  applySettings();
}

void FilesWindow::applySettings() {
  if (m_picker || m_photos) {
    return;
  }
  const FilesSettings& settings = m_app.settings();
  for (const auto& pane : m_panes) {
    if (pane != nullptr) {
      pane->setTabsAlways(settings.tabBar == FilesSettings::TabBar::Always);
      pane->setBehavior({.singleClick = settings.singleClick,
                         .newTabAtEnd = settings.newTab == FilesSettings::NewTab::End,
                         .fullPath = settings.fullPath,
                         .foldersFirst = settings.foldersFirst,
                         .typeToSearch = settings.typing == FilesSettings::Typing::Search,
                         .hiddenPlaces = settings.hidden});
    }
  }
  syncGit();
}

void FilesWindow::reloadGit() {
  for (const auto& [pane, watch] : m_git) {
    watch->refresh();
  }
}

void FilesWindow::applyListLayout(const ListColumnLayout& layout) {
  for (FileBrowser* pane : browsers()) {
    pane->setListLayout(layout);
  }
}

void FilesWindow::folderSizesChanged() {
  for (FileBrowser* pane : browsers()) {
    pane->folderSizesChanged();
  }
}

void FilesWindow::newViewChanged() {
  if (!m_picker && !m_photos) {
    for (const auto& pane : m_panes) {
      if (pane != nullptr) {
        pane->reloadView();
      }
    }
  }
}

void FilesWindow::toggleSidebar() {
  if (!m_window.sidebarOverlays()) {
    beginPaneSlide();
  }
  m_window.toggleSidebar(); // saved for the next window
  m_sidebarWanted = m_window.sidebarDocked();
}

void FilesWindow::toggleSplit() {
  if (m_picker.has_value()) {
    return;
  }
  if (m_closingPane.has_value()) {
    reopenPane();
    return;
  }
  if (m_panes[1] == nullptr) {
    makePane(1);
    m_panes[1]->jump(m_browser->location());
    buildPlaces(); // for when the new pane becomes active
    kLog.debug("split view on");
    beginPaneSlide();
    m_window.updateInPlace([this](Renderer& /*renderer*/) {
      m_panes[0]->showCrumbs(true);
      addPane(*m_panes[1], 1);
      m_filePanes->dock(std::nullopt);
    });
    m_arrivingPane = 1;
    m_hoverStale = true;
    animateSplit(0.0F);
    setActivePane(1);
    return;
  }
  // F3 again closes the inactive pane (spec §13), or sends one back out that is still on its way in.
  closePane(m_arrivingPane.value_or(1 - m_activePane));
}

void FilesWindow::closePane(std::size_t slot) {
  const bool active = slot == m_activePane;
  if (active) {
    setActivePane(1 - slot);
  }
  beginPaneSlide();
  m_closingPane = ClosingPane{.pane = std::move(m_panes[slot]), .slot = slot, .active = active, .compared = m_compareOn};
  if (slot == 0) {
    m_panes[0] = std::move(m_panes[1]);
  }
  m_arrivingPane.reset();
  m_activePane = 0;
  m_browser = m_panes[0].get();
  m_browser->setStatusSuffix({});
  kLog.debug("split view off");
  m_compareOn = false;
  m_browser->setRowMarks({});
  m_closingPane->pane->stopVideo();
  m_window.updateInPlace([this](Renderer& /*renderer*/) {
    releaseFocus(m_filePanes->pane(m_closingPane->slot));
    m_filePanes->dock(m_closingPane->slot);
    m_browser->showCrumbs(false);
  });
  m_browser->setCrumbAccent(false);
  m_hoverStale = true;
  animateSplit(slot == 1 ? 1.0F : -1.0F);
  refreshHeader();
  rememberPlace();
  m_browser->focusRename();
}

// The pane that slides out turns around.
void FilesWindow::reopenPane() {
  beginPaneSlide();
  ClosingPane back = std::move(*m_closingPane);
  m_closingPane.reset();
  if (back.slot == 0) {
    m_panes[1] = std::move(m_panes[0]);
  }
  m_panes[back.slot] = std::move(back.pane);
  m_activePane = 1 - back.slot;
  m_arrivingPane = back.slot;
  buildPlaces(); // the pane missed what changed while it was on its way out
  kLog.debug("split view on");
  m_window.updateInPlace([this](Renderer& /*renderer*/) {
    m_filePanes->dock(std::nullopt);
    m_browser->showCrumbs(true);
  });
  m_browser->setCrumbAccent(true);
  m_hoverStale = true;
  animateSplit(0.0F);
  if (back.active) {
    setActivePane(back.slot);
  } else {
    refreshSplitStatus();
    refreshHeader();
    rememberPlace();
  }
  if (back.compared) {
    m_compareOn = true;
    refreshCompare();
  }
}

void FilesWindow::dropClosedPane() {
  m_window.updateInPlace([this](Renderer& /*renderer*/) {
    {
      auto closed = m_filePanes->take(m_closingPane->slot);
      const FileBrowser::PathBarParts bar = m_closingPane->pane->pathBar();
      closed.push_back(m_paneBars->removeChild(bar.row));
      closed.push_back(m_paneBars->removeChild(bar.rule));
      m_window.input().forgetDetached(); // while the closed pane still lives
    }
    m_git.erase(m_closingPane->pane.get());
    m_closingPane.reset();
    m_splitAway = 1.0F;
  });
}

// target: FilePanes::show.
void FilesWindow::animateSplit(float target) {
  // Two panes need more room beside the details, one needs less.
  if (const bool wasShown = detailsShown(); m_stack != nullptr) {
    measureDetails(m_window.contentSize().first);
    if (detailsShown() != wasShown) {
      syncDetails();
    }
  }
  // A turn keeps its speed and may pass the place it left, but not the place at rest.
  const float low = std::min(target, m_splitAway) < 0.0F ? -1.0F : 0.0F;
  const float high = std::max(target, m_splitAway) > 0.0F ? 1.0F : 0.0F;
  m_splitAnim = m_window.animations().drive(
      m_splitAnim, m_splitAway, target, paneSpring(),
      [this, low, high](float v) {
        m_splitAway = std::clamp(v, low, high);
        showPanes();
        m_window.invalidate();
      },
      [this] {
        m_splitAnim = 0;
        m_arrivingPane.reset();
        // Out of the animation tick: the pane's own animations go with its nodes.
        DeferredCall::callLaterIfAlive(m_alive, [this] {
          if (m_closingPane.has_value() && m_splitAnim == 0) {
            dropClosedPane();
          }
        });
      },
      nullptr);
}

// Before a change of the room that the file panes have.
void FilesWindow::beginPaneSlide() {
  for (FileBrowser* pane : browsers()) {
    pane->beginSlide();
  }
}

std::vector<FileBrowser*> FilesWindow::browsers() const {
  std::vector<FileBrowser*> out;
  for (std::size_t slot = 0; slot < m_panes.size(); ++slot) {
    if (FileBrowser* pane = paneIn(slot); pane != nullptr) {
      out.push_back(pane);
    }
  }
  return out;
}

FileBrowser* FilesWindow::paneIn(std::size_t slot) const {
  if (m_closingPane.has_value()) {
    return slot == m_closingPane->slot ? m_closingPane->pane.get() : m_panes[0].get();
  }
  return m_panes[slot].get();
}

void FilesWindow::setActivePane(std::size_t index) {
  if (index == m_activePane) {
    return;
  }
  if (!m_window.hasSheet()) {
    releaseFocus(m_stack != nullptr ? m_filePanes->pane(m_activePane) : nullptr);
    releaseFocus(m_browser->searchArea());
  }
  m_browser->showPathBar(false);
  m_browser->releaseChrome();
  m_browser->setActive(false);
  m_activePane = index;
  m_browser = m_panes[index].get();
  m_browser->setActive(true);
  m_browser->showPathBar(true);
  for (std::size_t i = 0; i < m_panes.size(); ++i) {
    if (m_panes[i] != nullptr) {
      m_panes[i]->setCrumbAccent(i == index);
    }
  }
  kLog.debug("split active pane {}", index == 0 ? "left" : "right");
  onBrowserChanged();
  // The sidebar, header accessory and path bar follow the active pane.
  m_browser->refreshBarActions();
  m_window.rebuildSidebar();
  m_window.rebuildHeaderAccessory();
  m_window.refreshTitleSlot();
  m_browser->focusRename();
}

void FilesWindow::refreshSplitStatus() {
  if (m_panes[1] == nullptr) {
    return;
  }
  FileBrowser& other = *m_panes[m_activePane == 0 ? 1 : 0];
  std::string suffix = i18n::tr(m_activePane == 0 ? "files.pane.right" : "files.pane.left", "title", other.title());
  if (const auto free = other.freeSpace()) {
    suffix = i18n::tr("files.pane.free", "status", suffix, "size", formatFileSize(*free));
  }
  m_browser->setStatusSuffix(std::move(suffix));
  m_panes[m_activePane == 0 ? 1 : 0]->setStatusSuffix({});
}

// Spec §13: two panes, flex 1 each, a 0.5 px hairline between. The active pane's path bar spans both panes, under them
// (mockup §2 .pbar); a dialog has it above.
std::unique_ptr<PaneStack> FilesWindow::buildPanes() {
  auto row = std::make_unique<FilePanes>();
  m_filePanes = row.get();
  auto view = ui::column({.align = FlexAlign::Stretch});
  auto bars = ui::column({.out = &m_paneBars, .align = FlexAlign::Stretch});
  auto foot = ui::column({.align = FlexAlign::Stretch});
  Flex* under = m_picker.has_value() ? foot.get() : m_paneBars;
  if (m_picker.has_value()) {
    view->addChild(std::move(bars));
    view->addChild(std::move(row));
    view->addChild(std::move(foot));
  } else {
    view->addChild(std::move(row));
    view->addChild(std::move(bars));
  }
  for (std::size_t slot = 0; slot < m_panes.size(); ++slot) {
    if (FileBrowser* pane = paneIn(slot); pane != nullptr) {
      addPane(*pane, slot);
    }
  }
  m_filePanes->dock(m_closingPane.has_value() ? std::optional(m_closingPane->slot) : std::nullopt);
  return std::make_unique<PaneStack>(std::move(view), m_filePanes, under, [this] {
    std::vector<PaneStack::Bar> shown;
    for (const auto& pane : m_panes) {
      if (pane != nullptr && pane->pathBarShown()) {
        const FileBrowser::PathBarParts bar = pane->pathBar();
        shown.push_back({.row = bar.row, .rule = bar.rule, .trail = bar.trail});
      }
    }
    return shown;
  });
}

void FilesWindow::addPane(FileBrowser& pane, std::size_t slot) {
  const bool active = &pane == m_browser;
  auto content = pane.buildContent(active, m_panes[1] != nullptr || !active);
  const FileBrowser::PathBarParts bar = pane.pathBar();
  auto row = content->removeChild(bar.row);
  auto rule = content->removeChild(bar.rule);
  if (m_picker.has_value()) {
    m_paneBars->addChild(std::move(row));
    m_paneBars->addChild(std::move(rule));
  } else {
    m_paneBars->addChild(std::move(rule));
    m_paneBars->addChild(std::move(row));
  }
  if (slot == 1) {
    m_filePanes->setRule(ui::box({.fill = colorSpecFromRole(ColorRole::Separator)}), 0.5F * m_window.uiScale());
    const float least = kPaneMin * m_window.uiScale();
    m_filePanes->setShare(m_app.state().get<float>(kSplitShare, 0.5F), least);
    m_filePanes->setGrip(
        Tokens::spaceP8 * m_window.uiScale(),
        [this, least](float share) {
          m_filePanes->setShare(share, least);
          m_window.invalidate();
        },
        [this] {
          m_app.state().set(kSplitShare, m_filePanes->share());
          kLog.debug("split share {:.2f}", m_filePanes->share());
        });
  }
  m_filePanes->setPane(slot, std::move(content));
}

std::optional<FileBrowser::DropTarget> FilesWindow::dragOver(float x, float y) {
  // The inactive pane first: the active one owns the sidebar too, so it would match its rows.
  FileBrowser* other = m_panes[1] != nullptr ? m_panes[m_activePane == 0 ? 1 : 0].get() : nullptr;
  if (other != nullptr) {
    if (auto target = other->dragOver(x, y)) {
      m_browser->dragLeave();
      return target;
    }
    other->dragLeave();
  }
  return m_browser->dragOver(x, y);
}

const std::vector<fs::path>& FilesWindow::draggedPaths() const {
  for (const auto& pane : m_panes) {
    if (pane != nullptr && !pane->draggedPaths().empty()) {
      return pane->draggedPaths();
    }
  }
  return m_browser->draggedPaths();
}

void FilesWindow::loadTrash(std::function<void()> then) {
  // Every .trashinfo is read on a worker: a large Trash never holds up the window. The newest read wins, and the
  // callbacks of the reads it replaced run with it.
  if (then) {
    m_trashThen.push_back(std::move(then));
  }
  const LatestRequest::Ticket trashTicket = m_trashRequest.begin();
  const std::vector<fs::path> dirs = trashDirs();
  BlockingPool::instance().run(dirs, [this, dirs, trashTicket, alive = std::weak_ptr<bool>(m_alive)] {
    std::vector<TrashItem> items;
    std::vector<std::shared_ptr<const FileInfo>> rows;
    for (const fs::path& dir : dirs) {
      for (TrashItem& item : listTrash(dir)) {
        FileInfo info;
        info.name = (item.trashDir / "files" / item.name).string();
        info.setDisplayName(item.originalPath.filename().string());
        gchar* key = g_utf8_collate_key_for_filename(info.displayName().c_str(), -1);
        info.collateKey = key != nullptr ? key : "";
        g_free(key);
        info.isDir = item.isDir;
        info.kind = item.isDir ? FileKind::Directory : FileKind::File;
        info.size = item.size;
        info.contentType = item.isDir ? "inode/directory" : "application/octet-stream";
        rows.push_back(std::make_shared<const FileInfo>(std::move(info)));
        items.push_back(std::move(item));
      }
    }
    DeferredCall::callLater([this, trashTicket, alive, items = std::move(items), rows = std::move(rows)]() mutable {
      if (alive.expired() || !m_trashRequest.current(trashTicket)) {
        return;
      }
      m_trash = std::move(items);
      if (!m_picker.has_value()) {
        FileBrowser::Listing listing{.id = "trash", .title = i18n::tr("files.listing.trash"), .rows = std::move(rows), .activatable = false};
        // The Trash bar (Finder): what the Trash holds and Empty…, which asks first.
        listing.banner = [this](float s) {
          auto bar = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .paddingH = Tokens::spaceP12 * s,
                              .height = Tokens::sizeRowCompact * s + Tokens::spaceP8 * s});
          bar->addChild(ui::label({.text = m_trash.empty() ? i18n::tr("files.trash.empty-banner") : i18n::tr("files.trash.count", "items", noun(m_trash.size())),
                                   .fontSize = Style::fontSizeCaption * s, .color = colorSpecFromRole(ColorRole::Label2),
                                   .maxLines = 1, .ellipsize = TextEllipsize::End, .flexGrow = 1.0F}));
          bar->addChild(ui::button({.text = i18n::tr("files.trash.empty-button"), .enabled = !m_trash.empty(),
                                    .variant = ButtonVariant::Default, .onClick = [this] { askEmptyTrash(); }}));
          return bar;
        };
        if (inTrash()) {
          m_browser->showListing(std::move(listing));
        } else {
          m_trashListing = std::move(listing);
        }
        buildPlaces();
      }
      for (auto& call : std::exchange(m_trashThen, {})) {
        call();
      }
    });
  });
}

void FilesWindow::placeUsed() {
  if (isPicker() || m_photos) {
    return;
  }
  if (m_browser->listingId().empty() && (m_active || location() != m_usedPlace)) {
    m_usedPlace = location();
    m_app.folderUsed(m_usedPlace);
  } else {
    m_app.foldersChanged();
  }
}

std::vector<fs::path> FilesWindow::folders() const {
  std::vector<fs::path> out;
  for (const FileBrowser* pane : {m_browser, m_panes[m_activePane == 0 ? 1 : 0].get()}) {
    if (pane == nullptr) {
      continue;
    }
    if (pane->listingId().empty()) {
      out.push_back(pane->location());
    }
    for (const FileBrowser::SavedTab& tab : pane->savedTabs()) {
      if (!tab.folder.empty()) { // a listing: Recents, the Trash
        out.push_back(tab.folder);
      }
    }
  }
  return out;
}

void FilesWindow::placeFactsChanged() {
  buildPlaces(false);
  for (FileBrowser* pane : browsers()) {
    if (androidPlaceOf(m_app.androidPlaces(), pane->location()) != nullptr) {
      pane->showEmptyAgain();
    }
    if (pane->listingId() == "this-pc") {
      pane->showListing(thisPcListing());
    }
  }
  m_window.syncMenuBar(); // Format follows the drives
}

void FilesWindow::addAndroidPlaces(std::vector<FileBrowser::Place>& places) const {
  for (const AndroidPlace& place : m_app.androidPlaces()) {
    places.push_back({.label = place.name, .glyph = "device-mobile", .path = place.path,
                      .art = place.icon.empty() ? "phone" : place.icon});
  }
}

std::optional<FileBrowser::EmptyPage> FilesWindow::androidEmptyPage(const fs::path& folder, bool failed) {
  const AndroidPlace* place = androidPlaceOf(m_app.androidPlaces(), folder);
  if (place == nullptr) {
    return std::nullopt;
  }
  const std::string art = place->icon.empty() ? "folder" : place->icon;
  if (failed) {
    const bool offline = g_network_monitor_get_network_available(g_network_monitor_get_default()) == FALSE;
    const std::string key = offline ? "files.android.offline" : "files.android.failed";
    return FileBrowser::EmptyPage{.art = art, .title = i18n::tr(key, "app", place->name), .body = i18n::tr(key + "-body"),
                                  .action = i18n::tr("files.android.again"), .run = [this] { m_browser->reload(); }};
  }
  if (folder != place->path) {
    return std::nullopt;
  }
  m_app.readAndroidPlaces(); // the app may have answered only now
  if (!place->roots.has_value()) {
    return FileBrowser::EmptyPage{};
  }
  if (*place->roots > 0) {
    return std::nullopt;
  }
  return FileBrowser::EmptyPage{.art = art, .title = i18n::tr("files.android.sign-in", "app", place->name),
                                .body = i18n::tr("files.android.sign-in-body"),
                                .action = i18n::tr("files.android.open", "app", place->name),
                                .run = [this, id = place->desktopId()] { launchWith(id, {}); }};
}

void FilesWindow::buildPlaces(bool reread) {
  if (m_picker.has_value()) {
    // A picker returns files: no Trash, tags or phones. It offers the folders the user has in front of them in Files.
    std::vector<FileBrowser::Place> open;
    std::vector<std::string> labels;
    std::vector<fs::path> folders = m_app.openFolders();
    folders.resize(std::min(folders.size(), open_folders::kMost));
    for (const fs::path& folder : folders) {
      open.push_back(FileBrowser::placeFor(folder));
      open.back().group = FileBrowser::Place::Group::OpenNow;
      open.back().tooltip = FileUtils::contractUserPath(folder);
      labels.push_back(open.back().label);
    }
    std::vector<std::string> captions = open_folders::captions(labels, folders);
    std::string shown;
    for (std::size_t i = 0; i < open.size(); ++i) {
      shown += (i == 0 ? "" : ", ") + labels[i] + (captions[i].empty() ? std::string() : " (" + captions[i] + ")");
      open[i].caption = std::move(captions[i]);
    }
    kLog.debug("open now [{}]", Private{shown});
    if (reread) {
      m_app.readAndroidPlaces();
    }
    addAndroidPlaces(open);
    m_browser->setExtraPlaces(std::move(open));
    return;
  }
  std::vector<FileBrowser::Place> places{{.label = i18n::tr("files.listing.recents"), .glyph = "clock", .path = {}, .caption = {},
                                          .onClick = [this] { goRecents(); }, .id = "recents", .art = "recents",
                                          .group = FileBrowser::Place::Group::Favourites},
                                         {.label = i18n::tr("files.listing.starred"), .glyph = "star", .path = {}, .caption = {},
                                          .onClick = [this] { goStarred(); }, .id = "starred", .art = "starred",
                                          .group = FileBrowser::Place::Group::Favourites},
                                         {.label = i18n::tr("files.listing.this-pc"), .glyph = "device-desktop", .path = {}, .caption = {},
                                          .onClick = [this] { goThisPc(); }, .id = "this-pc", .art = "computer"}};
  if (reread) {
    m_app.readPlaceFacts();
  }
  // Folders the user added to the sidebar (Add to Sidebar), after Recents and Starred; gone ones stay hidden.
  for (const fs::path& pin : m_app.pins().paths()) {
    if (!m_app.pinGone(pin)) {
      places.push_back({.label = pin.filename().string(), .glyph = "folder", .path = pin, .id = "pin:" + pin.string(),
                        .art = "folder", .group = FileBrowser::Place::Group::Favourites,
                        .onReorder = [this, pin](const FileBrowser::Place& target, bool after) {
                          m_app.pins().moveNear(pin, target.path, after);
                          m_app.refreshPlaces();
                        }});
    }
  }
  // Sidebar Locations (mockup §1): the root drive's usage on This PC, then each removable drive with eject.
  for (const Volume& v : m_app.volumes()) {
    const float used = v.totalBytes > 0
                           ? static_cast<float>(v.totalBytes - v.freeBytes) / static_cast<float>(v.totalBytes)
                           : 0.0F;
    if (v.mountPoint == "/") {
      places[2].usage = std::round(used * 100.0F) / 100.0F; // whole percents: a smaller change draws the same bar
    } else if (v.removable) {
      places.push_back({.label = v.name, .glyph = "usb", .path = v.mountPoint, .art = "usb", .eject = true,
                        .onEject = [this, mount = v.mountPoint] { eject(mount); }});
    } else if (v.mountPoint != "/home") {
      // Internal drives mounted by fstab or root (/mnt) stay listed; Drives hides every mounted device.
      places.push_back({.label = v.name, .glyph = "usb", .path = v.mountPoint, .art = "drive"});
    }
  }
  // Vaults (mockup §17): a locked one opens the Unlock sheet; an unlocked one opens its folder and locks by eject.
  for (const Vaults::Vault& vault : m_app.vaults().list()) {
    const bool open = Vaults::unlocked(vault);
    places.push_back({.label = vault.name, .glyph = open ? "lock-open" : "lock",
                      .path = open ? vault.mount : fs::path(), .caption = {},
                      .onClick = open ? std::function<void()>() : [this, name = vault.name] { askUnlockVault(name); },
                      .id = "vault:" + vault.name, .art = "vault", .eject = open,
                      .onEject = [this, name = vault.name] { lockVault(name); }});
  }
  // Drives not mounted yet, and phones and cameras (no /dev mount): a click mounts and opens them.
  if (Drives* drives = m_app.drives()) {
    for (const Drives::Drive& d : drives->list()) {
      kLog.debug("sidebar drive:{}{}", d.id, d.encrypted ? " locked" : "");
      const char* glyph = d.kind == Drives::Kind::Phone    ? "device-mobile"
                          : d.kind == Drives::Kind::Camera ? "camera"
                          : d.encrypted                    ? "lock"
                                                           : "usb";
      places.push_back({.label = d.name, .glyph = glyph, .path = d.mounted ? d.root : fs::path(),
                        .caption = d.encrypted ? i18n::tr("files.drive.locked") : std::string(),
                        .onClick = d.mounted ? std::function<void()>() : [this, id = d.id] { mountDrive(id); },
                        .id = "drive:" + d.id,
                        .art = d.kind == Drives::Kind::Usb ? "usb" : d.kind == Drives::Kind::Drive ? "drive" : "",
                        .eject = d.mounted, .onEject = [this, root = d.root] { eject(root); }});
    }
  }
  addAndroidPlaces(places);
  // Paired Link phones (FILES-UI-SPEC §20): battery as the caption, "away" while not connected.
  if (LinkShare* link = m_app.linkShare(); link != nullptr && !isPicker()) {
    for (const LinkShare::Device& d : link->devices()) {
      kLog.debug("sidebar phone:{} {}", d.id, d.connected ? std::to_string(d.battery) : std::string("away"));
      places.push_back({.label = d.name, .glyph = "device-mobile",
                        .caption = !d.connected ? i18n::tr("files.phone.away")
                                   : d.battery >= 0 ? std::format("{} %", d.battery)
                                                    : std::string(),
                        .onClick = [this, id = d.id] { showPhone(id); }, .id = "phone:" + d.id, .art = "phone",
                        .dropFiles = d.connected});
    }
  }
  // Network closes the Locations group, after the drives (mockup §1).
  places.push_back({.label = i18n::tr("files.listing.network"), .glyph = "network", .onClick = [this] { goNetwork(); }, .id = "network",
                    .art = "network"});
  std::string smartNames;
  for (const SmartFolder& smart : smart_folders::load()) {
    smartNames += (smartNames.empty() ? std::string() : std::string(",")) + smart.name;
    places.push_back({.label = smart.name, .glyph = "folder-search", .onClick = [this, name = smart.name] { goSmart(name); },
                      .id = "smart:" + smart.name, .group = FileBrowser::Place::Group::Favourites});
  }
  kLog.debug("sidebar smart [{}]", Private{smartNames});
  std::string tagNames;
  for (const SidebarTag& tag : m_app.tags().sidebar()) {
    tagNames += (tagNames.empty() ? std::string() : std::string(",")) + tag.name;
    places.push_back({.label = tag.name, .glyph = "tag", .onClick = [this, name = tag.name] { goTag(name); },
                      .id = "tag:" + tag.name, .group = FileBrowser::Place::Group::Tags, .dot = rgbHex(tag.rgb)});
  }
  kLog.debug("sidebar tags [{}]", Private{tagNames});
  places.push_back({.label = i18n::tr("files.listing.trash"), .glyph = !m_trash.empty() ? "trash-x" : "trash", .path = {},
                    .caption = !m_trash.empty() ? std::to_string(m_trash.size()) : std::string(), .onClick = [this] { goTrash(); },
                    .id = "trash", .dropTrash = true, .art = "trash", .group = FileBrowser::Place::Group::Last});
  if (m_panes[1] != nullptr) {
    m_panes[m_activePane == 0 ? 1 : 0]->setExtraPlaces(places);
  }
  m_browser->setExtraPlaces(std::move(places));
}

void FilesWindow::rebuild() { m_window.requestRebuild(); }

void FilesWindow::goTag(const std::string& tag) {
  // Walks home on a worker the first time (cached 10 min); the listing fills in through tagsChanged().
  m_tagShown = tag;
  m_app.tags().refresh();
  m_browser->showListing(m_app.tags().listing(tag));
}

void FilesWindow::tagsChanged() {
  buildPlaces();
  for (FileBrowser* pane : browsers()) {
    if (pane->groupBy() == FileGroupBy::Tags) {
      pane->regroup();
    }
  }
  if (!m_tagShown.empty() && m_browser->listingId() == "tag:" + m_tagShown) {
    m_browser->showListing(m_app.tags().listing(m_tagShown));
  }
  if (m_tagManager != nullptr && m_window.hasSheet()) {
    m_tagManager->indexChanged();
  }
}

TagManagerSheet* FilesWindow::tagManager() const { return m_window.hasSheet() ? m_tagManager.get() : nullptr; }

void FilesWindow::openTagManager() {
  m_app.tags().refresh();
  m_tagManager = std::make_shared<TagManagerSheet>(TagManagerSheet::Host{
      .count = [this](const std::string& tag) { return m_app.tags().count(tag); },
      .unlisted = [this](const std::vector<TagDef>& config) { return m_app.tags().unlisted(config); },
      .renameOnFiles =
          [this](const std::string& old, const std::string& now) {
            m_tagOps.push_back({.tag = old, .tags = {old, now}, .mode = "rename"});
            runTagOps();
          },
      .removeFromFiles =
          [this](const std::string& tag) {
            m_tagOps.push_back({.tag = tag, .tags = {tag}, .mode = "remove"});
            runTagOps();
          },
      .configChanged = [this] { m_app.tags().configChanged(); },
      .close = [this] { m_window.dismissSheet(); },
      .rebuild = [this] { m_window.requestRebuild(); },
      .focus = [this](Input& input) { m_window.input().setFocus(input.inputArea()); },
  });
  m_window.presentSheet([sheet = m_tagManager](float scale) { return sheet->build(scale); },
                        [this] { m_tagManager->done(); });
}

void FilesWindow::runTagOps() {
  if (m_tagOpRunning || m_tagOps.empty()) {
    return;
  }
  m_tagOpRunning = true;
  TagFileOp op = std::move(m_tagOps.front());
  m_tagOps.pop_front();
  const auto next = [this] {
    m_tagOpRunning = false;
    DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
      if (!alive.expired()) {
        runTagOps();
      }
    });
  };
  m_app.tags().walkThen([this, alive = std::weak_ptr<bool>(m_alive), op = std::move(op), next] {
    if (alive.expired()) {
      return;
    }
    const auto paths = m_app.tags().paths(op.tag);
    kLog.debug("tag {} {} on {} files", op.mode, Private{op.tag}, paths.size());
    if (paths.empty() || m_app.fileOps() == nullptr) {
      next();
      return;
    }
    startJob(
        op.mode == "rename" ? "tag-rename" : "tag-remove", paths.size(),
        [&](FileOpsClient& ops, auto done) {
          ops.setTags(paths, op.tags, op.mode, [done, next](const std::string& job, const std::string& error) {
            if (job.empty()) {
              next();
            }
            done(job, error);
          });
        },
        [this, paths, next](const std::string& job) {
          m_app.tags().addJob(job);
          m_renameDone[job] = [this, paths, next](const std::string&) {
            m_app.tags().reread(paths);
            next();
          };
        });
  });
}

void FilesWindow::eject(const fs::path& mount) {
  // GIO finds the drive behind the mount and ejects it (udisks); a mount that cannot eject is unmounted.
  GFile* file = g_file_new_for_path(mount.c_str());
  GMount* gmount = g_file_find_enclosing_mount(file, nullptr, nullptr);
  g_object_unref(file);
  if (gmount == nullptr) {
    return;
  }
  // The app outlives every window; the callback reaches whichever windows are still open.
  struct Ctx {
    FilesApp* app;
    fs::path mount;
    bool eject;
    GMountOperation* op;
  };
  const bool canEject = g_mount_can_eject(gmount) != 0;
  auto* ctx = new Ctx{&m_app, mount, canEject, g_mount_operation_new()};
  // Comes after a second or two of writing; no bytes left means that it is over, which `done` says too.
  g_signal_connect(
      ctx->op, "show-unmount-progress",
      G_CALLBACK(+[](GMountOperation*, const char* /*message*/, gint64 /*left*/, gint64 bytesLeft, gpointer data) {
        const auto* c = static_cast<const Ctx*>(data);
        if (c->eject && bytesLeft != 0) {
          c->app->ejecting(c->mount);
        }
      }),
      ctx
  );
  const auto done = [](GObject* source, GAsyncResult* result, gpointer data) {
    std::unique_ptr<Ctx> c(static_cast<Ctx*>(data));
    g_signal_handlers_disconnect_by_data(c->op, c.get());
    g_object_unref(c->op);
    GError* error = nullptr;
    const bool ok = c->eject ? g_mount_eject_with_operation_finish(G_MOUNT(source), result, &error) != 0
                             : g_mount_unmount_with_operation_finish(G_MOUNT(source), result, &error) != 0;
    std::string message;
    if (!ok) {
      message = error != nullptr ? error->message : i18n::tr("files.drive.unknown-error");
      kLog.warn("eject {}: {}", Private{c->mount.string()}, message);
      g_clear_error(&error);
    }
    c->app->unmounted(c->mount, message, c->eject);
  };
  if (canEject) {
    g_mount_eject_with_operation(gmount, G_MOUNT_UNMOUNT_NONE, ctx->op, nullptr, done, ctx);
  } else {
    g_mount_unmount_with_operation(gmount, G_MOUNT_UNMOUNT_NONE, ctx->op, nullptr, done, ctx);
  }
  g_object_unref(gmount);
}

void FilesWindow::ejecting(const fs::path& mount) {
  showToast(i18n::tr("files.drive.ejecting", "name", mount.filename().string()), false);
  m_toastTimer.stop();
  m_ejectToast = true;
}

void FilesWindow::unmounted(const fs::path& mount, const std::string& error, bool unplug, bool tell) {
  if (std::exchange(m_ejectToast, false)) {
    m_toast.hide();
    syncToast();
  }
  if (!error.empty()) {
    if (tell) {
      showToast(i18n::tr("files.drive.cant-eject", "name", mount.filename().string(), "error", error), false);
    }
    return;
  }
  if (tell && unplug) {
    showToast(i18n::tr("files.drive.ejected", "name", mount.filename().string()), false);
  }
  // Every pane on the drive leaves it, not only the active one.
  for (FileBrowser* pane : browsers()) {
    const std::string at = pane->location().string();
    if (!at.empty() && (at == mount.string() || at.starts_with(mount.string() + "/"))) {
      pane->go(g_get_home_dir());
    }
  }
  loadTrash();
}

void FilesWindow::go(const fs::path& location) { m_browser->go(location); }

void FilesWindow::goTrash() {
  forgetTrashDirs(); // another app may have made a volume trash
  if (!inTrash()) {
    // The last read shows at once; the read below replaces it while the Trash still shows.
    m_browser->showListing(m_trashListing.id.empty()
                               ? FileBrowser::Listing{.id = "trash", .title = i18n::tr("files.listing.trash"), .rows = {}, .activatable = false}
                               : std::move(m_trashListing));
  }
  loadTrash();
}

std::function<bool()> FilesWindow::placeRequest() {
  return [this, ticket = m_placeRead.begin(), pane = m_browser, tab = m_browser->currentTab(), from = location(),
          listing = m_browser->listingId()] {
    return m_placeRead.current(ticket) && m_browser == pane && pane->currentTab() == tab && location() == from &&
           pane->listingId() == listing;
  };
}

void FilesWindow::goRecents() {
  // The shared GTK/Qt recent-files list; entries that no longer exist drop out. One can be on a mount that does not
  // answer, so workers read the list and then look at its files.
  const std::string file = (fs::path(g_get_user_data_dir()) / "recently-used.xbel").string();
  BlockingPool::instance().run<std::vector<fs::path>>(
      m_alive, [file] { return recentlyUsed(file); },
      [this, wanted = placeRequest()](const std::vector<fs::path>& used) {
        if (!wanted()) {
          return;
        }
        BlockingPool::instance().run<std::vector<std::shared_ptr<const FileInfo>>>(
            used, m_alive, [used] { return rowsOf(used, kRecentsMax, false); },
            [this, wanted](std::vector<std::shared_ptr<const FileInfo>> rows) {
              if (wanted()) {
                showRecents(std::move(rows), wanted);
              }
            }
        );
      }
  );
}

void FilesWindow::showRecents(std::vector<std::shared_ptr<const FileInfo>> rows, const std::function<bool()>& wanted) {
  FileBrowser::Listing listing{.id = "recents", .title = i18n::tr("files.listing.recents"), .rows = std::move(rows),
                               .activatable = true};
  if (m_picker.has_value() || !IndexSearch::available()) {
    m_browser->showListing(std::move(listing));
    return;
  }
  // Files changed in the last 30 days that no app reported (FB3): the index's newest documents, PDFs, images, sheets
  // and slides join the list. One show once every kind answered, so the page does not change under the pointer.
  struct Pending {
    FileBrowser::Listing listing;
    int left = 0;
  };
  static constexpr std::array<std::string_view, 5> kKinds{"doc", "pdf", "image", "sheet", "slides"};
  static constexpr int kRecentDays = 30;
  auto pending =
      std::make_shared<Pending>(Pending{.listing = std::move(listing), .left = static_cast<int>(kKinds.size())});
  const auto cutoff = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          (std::chrono::system_clock::now() - std::chrono::days(kRecentDays)).time_since_epoch()).count();
  for (const std::string_view kind : kKinds) {
    m_app.index().query({}, kind, [this, pending, cutoff, wanted, alive = std::weak_ptr<bool>(m_alive)](
                                      const std::string&, std::vector<std::shared_ptr<const FileInfo>> rows) {
      for (auto& row : rows) {
        auto& have = pending->listing.rows;
        if (row->mtimeNs >= cutoff && have.size() < kRecentsMax &&
            std::ranges::none_of(have, [&](const auto& r) { return r->name == row->name; })) {
          have.push_back(std::move(row));
        }
      }
      if (--pending->left == 0 && !alive.expired() && wanted()) {
        kLog.debug("recents {} rows", pending->listing.rows.size());
        m_browser->showListing(std::move(pending->listing));
      }
    });
  }
}

void FilesWindow::goStarred() {
  // Starred items that are gone (or on a drive that is not mounted) do not show; they stay in the list.
  const std::vector<fs::path> starred = m_app.starred().paths();
  BlockingPool::instance().run<std::vector<std::shared_ptr<const FileInfo>>>(
      starred, m_alive, [starred] { return rowsOf(starred, starred.size(), true); },
      [this, wanted = placeRequest()](std::vector<std::shared_ptr<const FileInfo>> rows) {
        if (wanted()) {
          m_browser->showListing({.id = "starred", .title = i18n::tr("files.listing.starred"),
                                  .rows = std::move(rows), .activatable = true});
        }
      }
  );
}

bool FilesWindow::selectionStarred() const {
  const auto paths = selectedPaths();
  return !paths.empty() && std::ranges::all_of(paths, [this](const fs::path& p) { return m_app.starred().contains(p); });
}

void FilesWindow::toggleStar() {
  const auto paths = selectedPaths();
  if (paths.empty() || inTrash()) {
    return;
  }
  const bool starred = m_app.starred().toggle(paths);
  showToast(paths.size() == 1 ? i18n::tr(starred ? "files.star.one-starred" : "files.star.one-unstarred", "name", paths.front().filename().string())
                              : i18n::tr(starred ? "files.star.many-starred" : "files.star.many-unstarred", "count", paths.size()),
            false);
  if (m_browser->listingId() == "starred") {
    goStarred();
  }
  if (m_photosPage != nullptr) {
    m_photosPage->starsChanged();
    return;
  }
  rebuild(); // the tiles draw their star when they are built
}

bool FilesWindow::selectionPinned() const {
  const auto paths = selectedPaths();
  return !paths.empty() && std::ranges::all_of(paths, [this](const fs::path& p) { return m_app.pins().contains(p); });
}

bool FilesWindow::selectionIsFolders() const {
  const auto rows = m_browser->selectedRows();
  return !rows.empty() && std::ranges::all_of(rows, [](const auto& row) { return row->isDir; });
}

void FilesWindow::togglePin() {
  const auto paths = selectedPaths();
  if (!selectionIsFolders() || inTrash()) {
    return;
  }
  const bool pinned = m_app.pins().toggle(paths);
  kLog.debug("{} {} folders", pinned ? "pinned" : "unpinned", paths.size());
  m_app.refreshPlaces();
}

void FilesWindow::showItemMenu(std::size_t index, float sceneX, float sceneY, AppWindow::ContextMenuOrigin origin) {
  if (index >= m_browser->rows().size()) {
    return;
  }
  m_shareAt = {.x = sceneX, .y = sceneY, .origin = origin};
  // A right click on an item outside the selection selects that item alone (Finder).
  const FileInfo& row = *m_browser->rows()[index];
  const fs::path clicked = m_browser->pathOf(row);
  if (!std::ranges::contains(selectedPaths(), clicked)) {
    m_browser->selectNames({row.name});
  }
  const auto paths = selectedPaths();
  if (paths.empty()) {
    return;
  }
  if (m_picker.has_value()) {
    std::vector<ContextMenuControlEntry> entries;
    const bool oneFolder = paths.size() == 1 && paths.front() == clicked && row.isDir;
    if (oneFolder && row.kind == FileKind::Directory && m_pickerDirectory && !m_browser->searchState() &&
        clicked.parent_path() == location()) {
      entries.push_back({.id = 3, .label = i18n::tr("files.picker.new-folder-inside"), .glyph = "folder-plus"});
    }
    entries.push_back({.id = 1, .label = i18n::tr("files.menu.copy-path"), .glyph = "copy"});
    if (oneFolder) {
      entries.push_back({.id = 2, .label = i18n::tr("files.menu.open-terminal"), .glyph = "terminal-2"});
    }
    m_window.openContextMenu(std::move(entries), sceneX, sceneY,
        [this, alive = std::weak_ptr<bool>(m_alive), here = m_pickerDirectory, clicked, inode = row.inode](std::int32_t id) {
          if (alive.expired() || !isPicker() || here != m_pickerDirectory) {
            return;
          }
          if (id == 3) {
            askPickerFolder(clicked, inode);
          } else if (id == 1 || id == 2) {
            m_app.commands().run(id == 1 ? "edit.copy-location" : "file.open-terminal");
          }
        }, origin);
    return;
  }
  CommandTable& commands = m_app.commands();
  std::vector<std::string> ids; // entry id - 1 -> command id
  std::vector<ContextMenuControlEntry> entries;
  auto* into = &entries; // or a submenu's rows
  const auto add = [&](const char* command, std::string label = {}, std::string glyph = {}) {
    const AppCommand* c = commands.find(command);
    if (c == nullptr || (c->enabled && !c->enabled())) {
      return;
    }
    ids.emplace_back(command);
    into->push_back({.id = static_cast<std::int32_t>(ids.size()),
                       .label = label.empty() ? c->label : std::move(label),
                       .shortcut = c->shortcut ? menuShortcut(*c->shortcut) : std::string(),
                       .glyph = std::move(glyph)});
  };
  const auto separator = [&] {
    if (!entries.empty() && !entries.back().separator) {
      entries.push_back({.separator = true});
    }
  };
  const std::string name = paths.size() == 1 ? paths.front().filename().string() : std::string();
  if (inTrash()) {
    add("file.restore");
    separator();
    add("file.info");
  } else if (m_photos) {
    // The few things people do with a photo; what else Files has for a file is under More.
    if (inPhotos() && m_browser->view() != FileBrowser::View::Gallery) {
      add("file.open");
    }
    add("edit.copy", {}, "copy");
    add("file.copy-to", {}, "folder-plus");
    entries.push_back(shareEntry(ids));
    add("file.star", i18n::tr(selectionStarred() ? "files.menu.unstar" : "files.menu.star"), "star");
    separator();
    add("photo.copy-edit", {}, "copy-plus");
    add("photo.paste-edit", {}, "wand");
    separator();
    add("file.info", {}, "info-circle");
    ids.emplace_back(kShowInFilesCommand);
    entries.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = i18n::tr("files.storage.show-in-files"), .glyph = "folder"});
    ContextMenuControlEntry more{.label = i18n::tr("files.photos.more"), .hasSubmenu = true};
    more.children.push_back(openWithEntry(paths, ids));
    into = &more.children;
    add("file.rename");
    add("file.duplicate");
    add("file.move-to", {}, "folder-share");
    add("file.copy-text", {}, "text-recognition");
    add("edit.copy-location");
    into = &entries;
    entries.push_back(std::move(more));
    separator();
    add("edit.trash", {}, "trash");
    entries.back().danger = ids.back() == "edit.trash";
  } else {
    // Mockup §4 .menu: Finder order, 16 symbols on the actions that have one, the tag dots, Trash in red.
    add("file.open");
    const bool oneFolder = paths.size() == 1 && row.isDir;
    if (oneFolder) {
      entries.push_back(openInEntry(static_cast<std::int32_t>(ids.size()) + 1));
      for (std::size_t i = 0; i < kOpenInCount; ++i) {
        ids.push_back(std::format("{}{}", kOpenInCommand, i));
      }
    }
    if (const AppCommand* c = commands.find("file.open-with"); c != nullptr && (!c->enabled || c->enabled())) {
      entries.push_back(openWithEntry(paths, ids));
    }
    separator();
    add("file.info", {}, "info-circle");
    add("file.rename");
    add("file.compress", name.empty() ? i18n::tr("files.menu.compress-many", "count", paths.size()) : i18n::tr("files.menu.compress-one", "name", name),
        "file-zip");
    add("file.extract-here");
    add("edit.copy", {}, "copy");
    add("file.copy-text", {}, "text-recognition");
    add("edit.cut", {}, "scissors");
    add("file.duplicate");
    add("file.copy-to", {}, "folder-plus");
    add("file.move-to", {}, "folder-share");
    add("edit.copy-location");
    add("file.make-link", {}, "link");
    separator();
    entries.push_back(shareEntry(ids));
    add("file.star", i18n::tr(selectionStarred() ? "files.menu.unstar" : "files.menu.star"), "star");
    add("file.pin", i18n::tr(selectionPinned() ? "files.menu.unpin" : "files.menu.pin"));
    if (!oneFolder) { // Open In has them for a folder
      add("file.open-terminal", {}, "terminal-2");
      add("file.open-admin", {}, "shield-lock");
    }
    // Actions ›: KDE service menus that cover the selection, X-KDE-Submenu groups as their own submenus.
    m_serviceActions = service_menus::forItems(paths);
    m_scripts = adminHere() == nullptr ? service_menus::scripts() : std::vector<service_menus::Script>{};
    if (!m_serviceActions.empty() || adminHere() == nullptr) {
      ContextMenuControlEntry actions{.label = i18n::tr("files.menu.actions"), .hasSubmenu = true};
      for (std::size_t i = 0; i < m_serviceActions.size(); ++i) {
        const auto& action = m_serviceActions[i];
        ids.push_back(std::format("service:{}", i));
        ContextMenuControlEntry row{.id = static_cast<std::int32_t>(ids.size()), .label = action.name};
        if (action.submenu.empty()) {
          actions.children.push_back(std::move(row));
          continue;
        }
        auto group = std::ranges::find_if(actions.children, [&](const auto& e) { return e.hasSubmenu && e.label == action.submenu; });
        if (group == actions.children.end()) {
          actions.children.push_back({.label = action.submenu, .hasSubmenu = true});
          group = actions.children.end() - 1;
        }
        group->children.push_back(std::move(row));
      }
      if (adminHere() == nullptr) {
        addScriptRows(actions, ids);
      }
      entries.push_back(std::move(actions));
    }
    // Tags: a click on a dot adds the tag to every selected item, or removes it when all have it.
    const auto defs = loadTagConfig();
    if (!defs.empty() && m_app.fileOps() != nullptr) {
      ContextMenuControlEntry tags{.label = i18n::tr("files.menu.tags")};
      for (std::size_t t = 0; t < defs.size(); ++t) {
        tags.dots.push_back({.id = static_cast<std::int32_t>(kTagEntryBase + t),
                             .color = ColorSpec{.role = std::nullopt, .fixed = rgbHex(defs[t].rgb), .alpha = 1.0F}});
      }
      entries.push_back(std::move(tags));
    }
    separator();
    add("edit.trash", adminHere() != nullptr ? i18n::tr("files.menu.delete-admin") : std::string(), "trash");
    entries.back().danger = !ids.empty() && ids.back() == "edit.trash";
  }
  m_window.openContextMenu(std::move(entries), sceneX, sceneY,
                           [this, ids, paths, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
                             if (alive.expired()) {
                               return;
                             }
                             if (id >= static_cast<std::int32_t>(kTagEntryBase)) {
                               const auto defs = loadTagConfig();
                               const auto t = static_cast<std::size_t>(id) - kTagEntryBase;
                               if (t < defs.size() && m_app.fileOps() != nullptr) {
                                 const bool all = std::ranges::all_of(paths, [&](const fs::path& p) {
                                   return std::ranges::contains(readTags(p), defs[t].name);
                                 });
                                 reportStartFailures(*m_app.fileOps(), [&] {
                                   m_app.fileOps()->setTags(
                                       paths, {defs[t].name}, all ? "remove" : "add",
                                       [this, paths, alive](const std::string& job, const std::string&) {
                                         if (job.empty() || alive.expired()) {
                                           return;
                                         }
                                         // The sidebar counts and a shown tag listing follow once the job lands.
                                         m_jobs.insert(job);
                                         m_app.tags().addJob(job);
                                         m_renameDone[job] = [this, paths](const std::string&) {
                                           m_app.tags().reread(paths);
                                         };
                                       });
                                 });
                               }
                               return;
                             }
                             if (id > 0 && static_cast<std::size_t>(id) <= ids.size()) {
                               runMenuCommand(ids[static_cast<std::size_t>(id) - 1], paths);
                             }
                           }, origin);
}

void FilesWindow::runMenuCommand(const std::string& command, const std::vector<fs::path>& paths) {
  kLog.debug("menu {}", command);
  if (command.starts_with("share.device:")) {
    shareTo(command.substr(std::string_view("share.device:").size()));
  } else if (command == "share.email") {
    shareByEmail();
  } else if (command == "share.save-copies") {
    saveCopies();
  } else if (command == "share.smaller" || command == "share.no-place") {
    toggleSendAs(command == "share.smaller");
  } else if (command == kShowInFilesCommand) {
    std::vector<std::string> items;
    std::ranges::transform(paths, std::back_inserter(items), [](const fs::path& path) { return path.string(); });
    m_app.showFromFileManager(FileManager1::Show::Items, items, tokenFor(m_app.loop().wayland(), m_window.wlSurface())(FilesApp::kAppId));
  } else if (command.starts_with(open_with::kOpenAppCommand)) {
    launchWith(command.substr(open_with::kOpenAppCommand.size()), paths);
  } else if (command.starts_with(open_with::kDefaultAppCommand)) {
    setDefaultApp(paths.front(), command.substr(open_with::kDefaultAppCommand.size()), {});
  } else if (command == open_with::kAlwaysOtherCommand) {
    presentOpenWith(paths, true);
  } else if (command.starts_with(kOpenInCommand)) {
    openIn(paths.front(), static_cast<OpenIn>(std::stoi(command.substr(kOpenInCommand.size()))));
  } else if (command.starts_with(kScriptCommand)) {
    runScript(std::stoul(command.substr(kScriptCommand.size())), paths);
  } else if (command.starts_with("service:")) {
    const std::size_t i = std::stoul(command.substr(std::string_view("service:").size()));
    if (i < m_serviceActions.size()) {
      const bool ok = service_menus::run(m_serviceActions[i], paths, location());
      kLog.info("service action {} on {} items{}", m_serviceActions[i].name, paths.size(), ok ? "" : " failed");
    }
  } else {
    m_app.commands().run(command);
  }
}

// The user's scripts under the service menus' rows, and the folder to put them in.
void FilesWindow::addScriptRows(ContextMenuControlEntry& actions, std::vector<std::string>& ids) {
  const auto separator = [&] {
    if (!actions.children.empty() && !actions.children.back().separator) {
      actions.children.push_back({.separator = true});
    }
  };
  separator();
  for (std::size_t i = 0; i < m_scripts.size(); ++i) {
    const auto& script = m_scripts[i];
    ids.push_back(std::format("{}{}", kScriptCommand, i));
    ContextMenuControlEntry row{.id = static_cast<std::int32_t>(ids.size()), .label = script.name};
    if (script.submenu.empty()) {
      actions.children.push_back(std::move(row));
    } else {
      if (i == 0 || m_scripts[i - 1].submenu != script.submenu) {
        actions.children.push_back({.label = script.submenu, .hasSubmenu = true});
      }
      actions.children.back().children.push_back(std::move(row));
    }
  }
  separator();
  if (const AppCommand* open = m_app.commands().find("go.scripts"); open != nullptr) {
    ids.emplace_back("go.scripts");
    actions.children.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = open->label, .glyph = "folder-open"});
  }
}

void FilesWindow::runScript(std::size_t index, const std::vector<fs::path>& paths) {
  if (index >= m_scripts.size() || paths.empty()) {
    return;
  }
  const service_menus::Script& script = m_scripts[index];
  // A list such as Recents is no folder: the script runs where the first item is.
  const fs::path folder = inFolder() ? location() : paths.front().parent_path();
  const bool ok = service_menus::runScript(
      script, paths, folder,
      [this, name = script.name,
       alive = std::weak_ptr<bool>(m_alive)](int code) {
        kLog.info("script {} ended with {}", Private{name}, code);
        if (!alive.expired() && code != 0) {
          showToast(i18n::tr("files.toast.script-failed", "name", name), false);
        }
      });
  kLog.info("script {} on {} items{}", Private{script.name}, paths.size(),
            ok ? "" : " did not start");
  if (!ok) {
    showToast(i18n::tr("files.toast.script-not-started", "name", script.name), false);
  }
}

void FilesWindow::openScripts() {
  const fs::path folder = service_menus::scriptsFolder();
  std::error_code ec;
  fs::create_directories(folder, ec);
  if (ec) {
    showToast(i18n::tr("files.window.create-failed", "name", folder.filename().string(), "error", ec.message()), false);
    return;
  }
  m_browser->openPathInNewTab(folder);
  showToast(i18n::tr("files.toast.scripts-hint"), false);
}

// The marks and the status line's note of each pane's repository; a compare has the marks to itself.
void FilesWindow::syncGit() {
  const bool on = !m_picker && !m_photos && m_app.settings().gitMarks;
  const auto panes = browsers();
  std::erase_if(m_git, [&](const auto& entry) {
    const bool there = std::ranges::contains(panes, entry.first);
    if (!on && there) {
      entry.second->show({}); // takes the marks away
    }
    return !on || !there;
  });
  if (!on) {
    return;
  }
  for (FileBrowser* pane : panes) {
    auto& watch = m_git[pane];
    if (watch == nullptr) {
      watch = std::make_unique<GitWatch>(m_app.watcher(), [this, pane](const git_status::Status* status) { showGit(*pane, status); });
    }
    watch->show(pane->listingId().empty() && !m_compareOn && adminHere() == nullptr ? pane->location() : fs::path());
  }
}

void FilesWindow::showGit(FileBrowser& pane, const git_status::Status* status) {
  std::map<std::string, ColorSpec> marks;
  std::string note;
  if (status != nullptr) {
    for (const auto& [path, mark] : status->marks) {
      marks[path] = colorSpecFromRole(mark == git_status::Mark::New       ? ColorRole::Success
                                      : mark == git_status::Mark::Changed ? ColorRole::Warning
                                                                          : ColorRole::Danger);
    }
    const auto part = [&](std::string text) { note += (note.empty() ? "" : " · ") + std::move(text); };
    if (!status->branch.empty()) {
      part(status->branch);
    }
    if (status->untracked) {
      part(i18n::tr("files.git.untracked"));
    }
    if (status->conflicts > 0) {
      part(i18n::trp("files.git.conflicts", static_cast<long>(status->conflicts)));
    }
    if (status->changed > 0) {
      part(i18n::trp("files.git.changed", static_cast<long>(status->changed)));
    }
    if (status->added > 0) {
      part(i18n::trp("files.git.new", static_cast<long>(status->added)));
    }
  }
  kLog.debug("git marks {} in {}", marks.size(), pane.location().string());
  pane.setStatusNote(std::move(note));
  if (!m_compareOn) {
    pane.setRowMarks(std::move(marks));
  }
}

ContextMenuControlEntry FilesWindow::shareEntry(std::vector<std::string>& ids) {
  ContextMenuControlEntry share = share::menuEntry(m_app.linkShare(), ids);
  if (sharesPhotos()) {
    addCopyRows(share, ids);
    share.children.push_back({.separator = true});
  }
  if (const AppCommand* c = m_app.commands().find("edit.copy-location"); c != nullptr && (!c->enabled || c->enabled())) {
    ids.push_back("edit.copy-location");
    share.children.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = c->label});
  }
  return share;
}

ContextMenuControlEntry FilesWindow::openWithEntry(const std::vector<fs::path>& paths, std::vector<std::string>& ids) {
  // Open With ›: the apps for the first item's type, the default first and marked, Always Open With ›, then the chooser.
  ContextMenuControlEntry entry{.label = i18n::tr("files.menu.open-with"), .hasSubmenu = true};
  const auto info = statFile(paths.front());
  const std::string type = info ? info->contentType.str() : std::string();
  if (!type.empty()) {
    entry.children = open_with::openRows(type, ids);
    if (!entry.children.empty()) {
      entry.children.push_back({.separator = true});
    }
    entry.children.push_back({.label = i18n::tr("files.menu.always-open-with"), .hasSubmenu = true,
                              .children = open_with::alwaysRows(type, ids)});
  }
  ids.emplace_back("file.open-with");
  entry.children.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = i18n::tr("files.menu.other-app")});
  return entry;
}

void FilesWindow::showAlwaysOpenWithMenu(const fs::path& file, float sceneX, float sceneY, std::function<void()> changed) {
  const auto info = statFile(file);
  const std::string type = info ? info->contentType.str() : std::string();
  std::vector<std::string> ids;
  std::vector<ContextMenuControlEntry> rows;
  if (!type.empty()) {
    rows = open_with::alwaysRows(type, ids);
  } else {
    ids.emplace_back(open_with::kAlwaysOtherCommand);
    rows.push_back({.id = 1, .label = i18n::tr("files.menu.other-app")});
  }
  m_window.openContextMenu(
      rows, sceneX, sceneY,
      [this, ids, file, changed = std::move(changed), alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
        if (alive.expired() || id <= 0 || static_cast<std::size_t>(id) > ids.size()) {
          return;
        }
        const std::string& command = ids[static_cast<std::size_t>(id) - 1];
        if (command.starts_with(open_with::kDefaultAppCommand)) {
          setDefaultApp(file, command.substr(open_with::kDefaultAppCommand.size()), changed);
        } else if (command == open_with::kAlwaysOtherCommand) {
          presentOpenWith({file}, true);
        }
      },
      AppWindow::ContextMenuOrigin::PopupButton);
}

void FilesWindow::setDefaultApp(const fs::path& file, const std::string& id, std::function<void()> changed) {
  const auto info = statFile(file);
  if (!info || info->contentType.empty()) {
    return;
  }
  const std::string type = info->contentType.str();
  default_apps::setDefaultFor(type, id + ".desktop",
                              [this, type, alive = std::weak_ptr<bool>(m_alive), changed = std::move(changed)](
                                  bool ok, const fs::path& failedPath) {
                                if (alive.expired()) {
                                  return;
                                }
                                if (!ok) {
                                  kLog.warn("default app for {}: could not write {}", type, failedPath.string());
                                  showToast(i18n::tr("files.toast.cant-set-default-app", "kind", open_with::kindNoun(type)), false);
                                }
                                if (m_details) {
                                  m_details->refresh();
                                }
                                if (changed) {
                                  changed();
                                }
                              });
}

void FilesWindow::showShareMenu(float sceneX, float sceneY, AppWindow::ContextMenuOrigin origin) {
  const auto paths = selectedPaths();
  if (paths.empty()) {
    return;
  }
  m_shareAt = {.x = sceneX, .y = sceneY, .origin = origin};
  std::vector<std::string> ids;
  auto rows = shareEntry(ids).children; // fills ids: before the callback below copies them
  m_window.openContextMenu(std::move(rows), sceneX, sceneY,
                           [this, ids, paths, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
                             if (!alive.expired() && id > 0 && static_cast<std::size_t>(id) <= ids.size()) {
                               runMenuCommand(ids[static_cast<std::size_t>(id) - 1], paths);
                             }
                           }, origin);
}

ContextMenuControlEntry FilesWindow::openInEntry(std::int32_t firstId) {
  const auto id = [firstId](OpenIn where) { return firstId + static_cast<std::int32_t>(where); };
  return {.label = i18n::tr("files.menu.open-in"),
          .hasSubmenu = true,
          .children = {
              {.id = id(OpenIn::NewTab), .label = i18n::tr("files.menu.in-new-tab"), .shortcut = "Ctrl+Enter"},
              {.id = id(OpenIn::OtherPane), .label = i18n::tr("files.menu.in-other-pane")},
              {.id = id(OpenIn::NewWindow), .label = i18n::tr("files.menu.in-new-window")},
              {.id = id(OpenIn::Terminal), .label = i18n::tr("files.menu.in-terminal"), .shortcut = "Shift+F4"},
              {.id = id(OpenIn::Administrator), .label = i18n::tr("files.menu.in-administrator")},
          },
          .glyph = "app-window"};
}

void FilesWindow::openIn(const fs::path& dir, OpenIn where) {
  kLog.debug("open in {} {}", static_cast<int>(where), dir.string());
  switch (where) {
  case OpenIn::NewTab: m_browser->openPathInNewTab(dir); break;
  case OpenIn::OtherPane:
    if (m_panes[1] == nullptr) {
      toggleSplit(); // makes the second pane the active one
    } else {
      setActivePane(m_activePane == 0 ? 1 : 0);
    }
    m_browser->jump(dir);
    break;
  case OpenIn::NewWindow: m_app.openWindow(dir); break;
  case OpenIn::Terminal:
    if (!openTerminalIn(dir, m_app.loop().wayland().requestActivationToken(m_window.wlSurface(), kTerminalAppId))) {
      showToast(i18n::tr("files.toast.no-terminal"), false);
    }
    break;
  case OpenIn::Administrator: openAsAdmin(dir); break;
  }
}

void FilesWindow::showPlaceMenu(const FileBrowser::Place& place, float sceneX, float sceneY) {
  enum Id : std::int32_t { Open = 1, CopyPath, Unpin, Hide, Eject, EmptyTrash, Info, OpenInFirst };
  const bool folder = !place.path.empty();
  const bool trash = place.id == "trash";
  std::vector<ContextMenuControlEntry> entries{{.id = Open, .label = i18n::tr("files.menu.open"), .glyph = "folder-open"}};
  if (folder) {
    entries.push_back(openInEntry(OpenInFirst));
    entries.push_back({.separator = true});
    entries.push_back({.id = CopyPath, .label = i18n::tr("files.menu.copy-path"), .glyph = "copy"});
    if (place.id.starts_with("pin:")) {
      entries.push_back({.id = Unpin, .label = i18n::tr("files.menu.unpin"), .glyph = "pinned-off"});
    }
    if (place.eject) {
      entries.push_back({.id = Eject, .label = i18n::tr("files.menu.eject"), .glyph = "player-eject"});
    }
    entries.push_back({.separator = true});
    entries.push_back({.id = Info, .label = i18n::tr("files.menu.get-info"), .glyph = "info-circle"});
  } else if (trash) {
    entries.push_back({.separator = true});
    entries.push_back({.id = EmptyTrash, .label = i18n::tr("files.menu.empty-trash"), .enabled = !m_trash.empty(), .glyph = "trash-x"});
  }
  if (const std::string row = hideableRow(place); !row.empty()) {
    entries.push_back({.separator = true});
    entries.push_back({.id = Hide, .label = i18n::tr(row == "tags" ? "files.menu.hide-tags" : "files.menu.hide-place"), .glyph = "eye-off"});
  }
  kLog.debug("menu place {}",
             Private{place.id.empty() ? place.path.string() : place.id});
  m_window.openContextMenu(std::move(entries), sceneX, sceneY,
                           [this, place, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
                             if (alive.expired()) {
                               return;
                             }
                             switch (id) {
                             case Open:
                               if (place.onClick) {
                                 place.onClick();
                               } else {
                                 go(place.path);
                               }
                               break;
                             case CopyPath: copyPaths({place.path}); break;
                             case Unpin:
                               m_app.pins().toggle({place.path});
                               m_app.refreshPlaces();
                               break;
                             case Hide: hidePlace(place); break;
                             case Eject: eject(place.path); break;
                             case EmptyTrash: emptyTrash(); break;
                             case Info: getInfo({place.path}); break;
                             default:
                               if (id >= OpenInFirst) {
                                 openIn(place.path, static_cast<OpenIn>(id - OpenInFirst));
                               }
                               break;
                             }
                           });
}

// The name in files.toml of the row the sidebar can hide: the user's own rows go by Unpin, a drive when it is ejected.
std::string FilesWindow::hideableRow(const FileBrowser::Place& place) {
  if (place.group == FileBrowser::Place::Group::OpenNow) {
    return {};
  }
  if (place.id.starts_with("tag:")) {
    return "tags";
  }
  const std::string& name = !place.id.empty() ? place.id : place.art;
  return std::ranges::contains(files_settings::kSidebarRows, std::string_view(name)) ? name : std::string();
}

void FilesWindow::hidePlace(const FileBrowser::Place& place) {
  const std::string row = hideableRow(place);
  const auto show = [this, row](bool shown) {
    m_app.changeSettings([&](FilesSettings& next) {
      if (shown) {
        next.hidden.erase(row);
      } else {
        next.hidden.insert(row);
      }
    });
  };
  show(false);
  kLog.debug("sidebar hides {}", Private{row});
  m_toast.show(i18n::tr("files.toast.place-hidden", "name", row == "tags" ? i18n::tr("files.menu.tags") : place.label),
               i18n::tr("files.window.undo"), [show] { show(true); });
  startToastTimer();
  syncToast();
}

void FilesWindow::showBackgroundMenu(float sceneX, float sceneY) {
  const bool picker = m_picker.has_value();
  kLog.debug("menu background");
  // Entry ids: 1..n commands, then the Sort By and View rows, then the folder's Get Info.
  constexpr std::int32_t kSortBase = 2000;
  constexpr std::int32_t kViewBase = 2100;
  constexpr std::int32_t kFolderInfo = 2200;
  constexpr std::int32_t kPickerFolder = 2201;
  constexpr std::int32_t kTemplateBase = 2300;
  const auto templateFiles = templates();
  CommandTable& commands = m_app.commands();
  std::vector<std::string> ids;
  std::vector<ContextMenuControlEntry> entries;
  const auto add = [&](const char* command, std::string glyph = {}) {
    const AppCommand* c = commands.find(command);
    if (c == nullptr || (c->enabled && !c->enabled())) {
      return;
    }
    ids.emplace_back(command);
    entries.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = c->label,
                       .shortcut = c->shortcut ? menuShortcut(*c->shortcut) : std::string(), .glyph = std::move(glyph)});
  };
  const bool folder = !location().empty() && m_browser->listingId().empty();
  if (picker) {
    if (const auto* command = commands.find("file.new-folder"); folder && !m_browser->searchState() && command) {
      entries.push_back({.id = kPickerFolder, .label = i18n::tr("files.picker.new-folder"),
                         .shortcut = command->shortcut ? menuShortcut(*command->shortcut) : std::string(),
                         .enabled = canCreatePickerFolder(), .glyph = "folder-plus"});
    }
    add("go.path", "folder-search");
    entries.push_back({.separator = true});
  } else if (folder) {
    add("file.new-folder", "folder-plus");
    // New Document ›: the ~/Templates files; none = the submenu says why in one disabled row (the long reason
    // on the row itself would set the menu width).
    ContextMenuControlEntry doc{.label = i18n::tr("files.menu.new-document"), .hasSubmenu = true, .glyph = "file-plus"};
    if (const AppCommand* empty = commands.find("file.new-file"); empty != nullptr && empty->enabled()) {
      ids.emplace_back("file.new-file");
      doc.children.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = i18n::tr("files.menu.empty-file"),
                              .shortcut = empty->shortcut ? menuShortcut(*empty->shortcut) : std::string(), .glyph = "file"});
      doc.children.push_back({.separator = true});
    }
    if (templateFiles.empty()) {
      doc.children.push_back({.label = i18n::tr("files.menu.no-templates"), .enabled = false});
    }
    for (std::size_t i = 0; i < templateFiles.size(); ++i) {
      doc.children.push_back({.id = kTemplateBase + static_cast<std::int32_t>(i),
                              .label = templateFiles[i].stem().string(),
                              .glyph = templateGlyph(templateFiles[i])});
    }
    entries.push_back(std::move(doc));
    add("edit.paste", "clipboard");
    entries.push_back({.separator = true});
  }
  static constexpr std::array kSorts{std::pair{FileSortKey::Name, "files.sort.name"}, std::pair{FileSortKey::Modified, "files.sort.modified"},
                                     std::pair{FileSortKey::Size, "files.sort.size"}, std::pair{FileSortKey::Kind, "files.sort.kind"}};
  ContextMenuControlEntry sort{.label = i18n::tr("files.menu.sort-by"), .hasSubmenu = true};
  for (std::size_t i = 0; i < kSorts.size(); ++i) {
    sort.children.push_back({.id = kSortBase + static_cast<std::int32_t>(i), .label = i18n::tr(kSorts[i].second), .radio = true,
                             .toggleState = m_browser->sortKey() == kSorts[i].first ? 1 : 0});
  }
  entries.push_back(std::move(sort));
  static constexpr std::array kViews{"files.view.icons", "files.view.list", "files.view.columns", "files.view.gallery"};
  ContextMenuControlEntry view{.label = i18n::tr("desk.menu.view"), .hasSubmenu = true};
  for (std::size_t i = 0; i < kViews.size(); ++i) {
    view.children.push_back({.id = kViewBase + static_cast<std::int32_t>(i), .label = i18n::tr(kViews[i]), .radio = true,
                             .toggleState = static_cast<std::size_t>(m_browser->view()) == i ? 1 : 0});
  }
  entries.push_back(std::move(view));
  if (const AppCommand* hidden = commands.find("view.hidden")) {
    ids.emplace_back("view.hidden");
    entries.push_back({.id = static_cast<std::int32_t>(ids.size()), .label = hidden->label,
                       .shortcut = hidden->shortcut ? menuShortcut(*hidden->shortcut) : std::string(),
                       .checkmark = true, .toggleState = m_browser->showHidden() ? 1 : 0});
  }
  add("view.options");
  if (folder) {
    entries.push_back({.separator = true});
    add("edit.copy-location", "copy");
    add("file.open-terminal", "terminal-2");
    if (!picker) {
      entries.push_back({.id = kFolderInfo, .label = i18n::tr("files.menu.get-info"), .glyph = "info-circle"});
    }
  }
  m_window.openContextMenu(std::move(entries), sceneX, sceneY,
                           [this, ids, templateFiles, here = m_pickerDirectory, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
                             if (alive.expired()) {
                               return;
                             }
                             if (id >= kSortBase && id < kSortBase + static_cast<std::int32_t>(kSorts.size())) {
                               kLog.debug("menu sort {}", kSorts[static_cast<std::size_t>(id - kSortBase)].second);
                               // setSort flips the direction on the current key; the menu only picks the key.
                               if (const FileSortKey key = kSorts[static_cast<std::size_t>(id - kSortBase)].first;
                                   key != m_browser->sortKey()) {
                                 m_browser->setSort(key);
                               }
                             } else if (id >= kViewBase && id < kViewBase + static_cast<std::int32_t>(kViews.size())) {
                               kLog.debug("menu view {}", kViews[static_cast<std::size_t>(id - kViewBase)]);
                               m_browser->setView(static_cast<FileBrowser::View>(id - kViewBase));
                             } else if (id == kPickerFolder) {
                               if (here && here == m_pickerDirectory && isPicker()) {
                                 newFolder();
                               }
                             } else if (id == kFolderInfo) {
                               kLog.debug("menu folder info");
                               getInfo();
                             } else if (id >= kTemplateBase &&
                                        id < kTemplateBase + static_cast<std::int32_t>(templateFiles.size())) {
                               newFromTemplate(templateFiles[static_cast<std::size_t>(id - kTemplateBase)]);
                             } else if (id > 0 && static_cast<std::size_t>(id) <= ids.size()) {
                               kLog.debug("menu {}", ids[static_cast<std::size_t>(id) - 1]);
                               m_app.commands().run(ids[static_cast<std::size_t>(id) - 1]);
                             }
                           });
}

void FilesWindow::slideTerminal(float target) {
  m_terminalAnim = m_window.animations().drive(
      m_terminalAnim, m_terminalMix, target, paneSpring(),
      [this](float v) {
        m_terminalMix = std::clamp(v, 0.0F, 1.0F);
        showPanes();
        m_window.invalidate();
      },
      [this] {
        m_terminalAnim = 0;
        // Out of the animation tick: the pane's own animations go with its nodes.
        DeferredCall::callLaterIfAlive(m_alive, [this] {
          if (!m_terminalOpen && m_terminalAnim == 0) {
            m_window.updateInPlace([this](Renderer& /*renderer*/) { dropTerminal(); });
          }
        });
      },
      nullptr);
  m_window.invalidate();
}

// Takes the closed terminal pane out of the scene; its session stays when the shell still runs.
void FilesWindow::dropTerminal() {
  const auto closed = m_stack->takeTerminal();
  m_window.input().forgetDetached(); // while the closed pane still lives
  if (m_terminal != nullptr) {
    m_terminal->detach();
  }
  if (m_terminalRetired != nullptr) {
    m_terminalRetired->detach();
    m_terminalRetired.reset();
  }
}

void FilesWindow::closeTerminal() {
  m_terminalOpen = false;
  kLog.debug("terminal pane off");
  syncPaneButtons();
  if (m_stack != nullptr) {
    releaseFocus(m_stack->terminal());
    m_stack->dockTerminal(false);
  }
  m_hoverStale = true;
  slideTerminal(0.0F);
  m_browser->focusRename();
}

void FilesWindow::toggleTerminal() {
  if (m_terminalOpen) {
    closeTerminal();
    return;
  }
  if (m_terminal == nullptr || !m_terminal->running()) {
    if (m_terminalRetired != nullptr) { // the ended shell's pane still slides out
      m_window.updateInPlace([this](Renderer& /*renderer*/) { dropTerminal(); });
    }
    const fs::path dir = m_browser->listingId().empty() ? location() : fs::path(g_get_home_dir());
    const float paneHeight = m_app.state().get<float>("/files/terminal_height", TerminalPane::kDefaultHeight);
    m_terminal = std::make_unique<TerminalPane>(
        m_app.loop(), m_window, dir, paneHeight, TerminalPane::Host{
                 .cwdChanged =
                     [this](const fs::path& cwd) {
                       if (cwd != location()) {
                         go(cwd);
                       }
                     },
                 .exited =
                     [this] {
                       m_terminalRetired = std::move(m_terminal);
                       closeTerminal();
                     },
                 .rebuild =
                     [this] {
                       m_window.updateInPlace([this](Renderer& renderer) {
                         const auto old = m_stack->takeTerminal();
                         if (old != nullptr) {
                           m_window.input().forgetDetached(); // while the old nodes still live
                           const auto [width, height] = m_window.contentSize();
                           addTerminal(renderer, width, height);
                         }
                       });
                     },
                 .focus = [this](InputArea* area) { m_window.input().setFocus(area); },
                 .resizing = [this](float height) { m_stack->setTerminalHeight(height * m_window.uiScale()); },
                 .resized = [this](float height) { m_app.state().set("/files/terminal_height", height); },
             });
    if (!m_terminal->running()) {
      m_terminal.reset();
      showToast(i18n::tr("files.toast.terminal-failed"), false);
      return;
    }
  }
  m_terminalOpen = true;
  kLog.debug("terminal pane on");
  if (m_terminalAnim == 0) {
    m_terminalMix = 0.0F;
  }
  syncPaneButtons();
  m_window.updateInPlace([this](Renderer& renderer) {
    if (m_stack->terminal() == nullptr) {
      const auto [width, height] = m_window.contentSize();
      addTerminal(renderer, width, height);
    }
  });
  if (m_stack != nullptr) {
    m_stack->dockTerminal(true);
  }
  m_hoverStale = true;
  slideTerminal(1.0F);
  // The pane takes the keys once it is built (Dolphin focuses its terminal on F4).
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
    if (!alive.expired() && m_terminal != nullptr && m_terminalOpen) {
      m_terminal->focus();
    }
  });
}

void FilesWindow::toggleCompare() {
  m_compareOn = m_panes[1] != nullptr && !m_compareOn;
  kLog.debug("compare {}", m_compareOn ? "on" : "off");
  refreshCompare();
  syncGit();
  // The click that runs this is a button of the header.
  DeferredCall::callLaterIfAlive(m_alive, [this] { refreshHeader(); });
}

void FilesWindow::refreshCompare() {
  if (m_panes[1] == nullptr) {
    m_compareOn = false;
  }
  const auto marksOf = [](const std::map<std::string, folder_compare::Mark>& marks) {
    std::map<std::string, ColorSpec> out;
    for (const auto& [name, mark] : marks) {
      switch (mark) {
      case folder_compare::Mark::Same: break;
      case folder_compare::Mark::Newer: out[name] = colorSpecFromRole(ColorRole::Accent); break;
      case folder_compare::Mark::Older: out[name] = colorSpecFromRole(ColorRole::Label3); break;
      case folder_compare::Mark::OnlyLeft: out[name] = colorSpecFromRole(ColorRole::Success); break;
      case folder_compare::Mark::OnlyRight: out[name] = colorSpecFromRole(ColorRole::Warning); break;
      }
    }
    return out;
  };
  ++m_compareRun;
  m_compare = {}; // the old answer is not for these folders, and after a sync not for what they hold
  if (!m_compareOn || !m_panes[0]->listingId().empty() || !m_panes[1]->listingId().empty()) {
    for (const auto& pane : m_panes) {
      if (pane != nullptr) {
        pane->setRowMarks({});
      }
    }
    return;
  }
  m_comparedDirs = {m_panes[0]->location(), m_panes[1]->location()};
  // Nested folders are walked to the bottom: on a worker, the marks land when it is done.
  const std::array<fs::path, 2> compared{m_comparedDirs.first, m_comparedDirs.second};
  BlockingPool::instance().run(compared, [left = m_comparedDirs.first, right = m_comparedDirs.second,
                                          hidden = m_browser->showHidden(), run = m_compareRun,
                                          alive = std::weak_ptr<bool>(m_alive), this, marksOf] {
    auto r = folder_compare::compare(left, right, hidden);
    DeferredCall::callLater([this, alive, run, marksOf, r = std::move(r)]() mutable {
      if (alive.expired() || run != m_compareRun || m_panes[1] == nullptr) {
        return;
      }
      kLog.debug("compare same {} differ {} only-left {} only-right {}{}", r.same, r.differ, r.onlyLeft, r.onlyRight,
                 r.truncated ? " (truncated)" : "");
      m_panes[0]->setRowMarks(marksOf(r.left));
      m_panes[1]->setRowMarks(marksOf(r.right));
      m_compare = std::move(r);
      m_window.invalidate();
    });
  });
}

void FilesWindow::sendToOtherPane(bool move) {
  if (m_panes[1] == nullptr) {
    return;
  }
  const std::vector<fs::path> sources = selectedPaths();
  const fs::path target = m_panes[m_activePane == 0 ? 1 : 0]->location();
  if (sources.empty() || target.empty()) {
    return;
  }
  if (move) {
    startJob("move", sources.size(), [&](FileOpsClient& ops, auto done) { ops.move(sources, target, done); });
  } else {
    startJob("copy", sources.size(), [&](FileOpsClient& ops, auto done) { ops.copy(sources, target, done); });
  }
}

void FilesWindow::duplicateSelection() {
  // The daemon names a copy into the item's own folder "x (copy)". Search results lie in several folders: a job each.
  std::map<fs::path, std::vector<fs::path>> byFolder;
  for (const fs::path& path : selectedPaths()) {
    byFolder[path.parent_path()].push_back(path);
  }
  for (const auto& [folder, sources] : byFolder) {
    startJob("copy", sources.size(), [&](FileOpsClient& ops, auto done) { ops.copy(sources, folder, done); });
  }
}

void FilesWindow::sendToFolder(bool move) {
  const std::vector<fs::path> sources = selectedPaths();
  if (sources.empty()) {
    return;
  }
  const std::string title = sources.size() == 1
      ? i18n::tr(move ? "files.picker.move-one-to" : "files.picker.copy-one-to", "name", sources.front().filename().string())
      : i18n::trp(move ? "files.picker.move-many-to" : "files.picker.copy-many-to", static_cast<long>(sources.size()));
  kLog.debug("{} to: ask for a folder", move ? "move" : "copy");
  m_app.pickFiles(
      title, i18n::tr(move ? "files.picker.move-here" : "files.picker.copy-here"),
      [this, move, sources, alive = std::weak_ptr<bool>(m_alive)](std::vector<fs::path> picked) {
        if (alive.expired() || picked.empty()) {
          return;
        }
        startJob(move ? "move" : "copy", sources.size(), [&](FileOpsClient& ops, auto done) {
          if (move) {
            ops.move(sources, picked.front(), done);
          } else {
            ops.copy(sources, picked.front(), done);
          }
        });
      },
      true, sources.front().parent_path());
}

void FilesWindow::syncCompare() {
  if (!m_compareOn || m_panes[1] == nullptr || m_syncing) {
    return;
  }
  // Only what was compared is sent: a pane that moved on since must not count, nor a compare that still runs.
  const std::pair shown{m_panes[0]->location(), m_panes[1]->location()};
  if (std::pair{m_compare.leftRoot, m_compare.rightRoot} != shown) {
    if (m_comparedDirs != shown) {
      refreshCompare();
    }
    return;
  }
  const bool fromLeft = m_activePane == 0;
  // One copy job per destination folder: the daemon copies many sources into one folder.
  auto byFolder = folder_compare::syncPlan(m_compare, fromLeft);
  kLog.debug("sync {} items in {} folders {} -> {}", (fromLeft ? m_compare.sendLeft : m_compare.sendRight).size(),
             byFolder.size(), (fromLeft ? shown.first : shown.second).string(),
             (fromLeft ? shown.second : shown.first).string());
  if (byFolder.empty()) {
    showToast(i18n::tr("files.toast.in-sync"), false);
    return;
  }
  // One job at a time: the window shows one conflict sheet, so a second job's question would wait unseen.
  for (auto& [folder, sources] : byFolder) {
    m_syncQueue.emplace_back(folder, std::move(sources));
  }
  m_syncing = true;
  runSyncQueue();
}

void FilesWindow::runSyncQueue() {
  if (m_syncQueue.empty()) {
    m_syncing = false;
    refreshCompare();
    return;
  }
  auto [into, sources] = std::move(m_syncQueue.front());
  m_syncQueue.pop_front();
  const auto next = [this, alive = std::weak_ptr<bool>(m_alive)] {
    DeferredCall::callLater([this, alive] {
      if (!alive.expired()) {
        runSyncQueue();
      }
    });
  };
  startJob(
      "sync", sources.size(),
      [&](FileOpsClient& ops, auto done) {
        ops.copy(sources, into, [this, done, next](const std::string& job, const std::string& error) {
          if (job.empty()) {
            m_syncQueue.clear(); // the daemon refused: the rest would fail the same way
            next();
          }
          done(job, error);
        });
      },
      [this, next](const std::string& job) {
        // A cancelled or failed folder ends the sync; the compare that follows shows what is left.
        m_renameDone[job] = [this, next](const std::string& error) {
          if (!error.empty()) {
            m_syncQueue.clear();
          }
          next();
        };
      });
}

CompressSheet* FilesWindow::compressSheet() const { return m_window.hasSheet() ? m_compress.lock().get() : nullptr; }

ExtractSheet* FilesWindow::extractSheet() const { return m_window.hasSheet() ? m_extract.lock().get() : nullptr; }

BatchRenameSheet* FilesWindow::batchRenameSheet() const {
  return m_window.hasSheet() ? m_batchRename.lock().get() : nullptr;
}

SmartFolderSheet* FilesWindow::smartSheet() const { return m_window.hasSheet() ? m_smartSheet.get() : nullptr; }

bool FilesWindow::inSmartFolder() const { return m_browser->listingId().starts_with("smart:"); }

bool FilesWindow::canSaveSearch() const {
  const auto state = m_browser->searchState();
  return state.has_value() && (!state->text.empty() || state->kind != FileBrowser::SearchKind::All);
}

void FilesWindow::presentSmartSheet(SmartFolder folder, std::string original) {
  const fs::path here = m_browser->listingId().empty() ? location() : fs::path();
  m_smartSheet = std::make_shared<SmartFolderSheet>(
      std::move(folder), here, std::move(original),
      [this](const SmartFolder& saved, const std::string& was) {
        auto all = smart_folders::load();
        const auto it = std::ranges::find(all, was.empty() ? saved.name : was, &SmartFolder::name);
        if (it != all.end()) {
          *it = saved;
        } else {
          all.push_back(saved);
        }
        smart_folders::save(all);
        kLog.info("smart folder saved {}: {}", Private{saved.name},
                  Private{saved.sentence()});
        m_app.tags().configChanged(); // every window's sidebar
        goSmart(saved.name);
      },
      [this] { m_window.dismissSheet(); }, [this] { m_window.requestRebuild(); });
  m_window.presentSheet([sheet = m_smartSheet](float scale) { return sheet->build(scale); },
                        [this] { m_window.dismissSheet(); });
}

void FilesWindow::newSmartFolder(bool fromSearch) {
  SmartFolder folder{.name = "", .text = "", .kind = "", .days = 0, .folder = {}};
  if (const auto state = m_browser->searchState(); fromSearch && state.has_value()) {
    using Kind = FileBrowser::SearchKind;
    folder.text = state->text;
    folder.kind = state->kind == Kind::Pdf     ? "pdf"
                  : state->kind == Kind::Image ? "image"
                  : state->kind == Kind::Doc   ? "doc"
                  : state->kind == Kind::Sheet ? "sheet"
                                               : "";
    folder.days = state->kind == Kind::Recent ? 30 : 0;
    if (state->scope != FileBrowser::SearchScope::Everywhere && m_browser->listingId().empty()) {
      folder.folder = location();
    }
    folder.name = !folder.text.empty() ? folder.text : i18n::tr("files.listing.saved-search");
  }
  presentSmartSheet(std::move(folder), {});
}

void FilesWindow::editSmartFolder() {
  const auto all = smart_folders::load();
  const auto it = std::ranges::find(all, m_smartShown, &SmartFolder::name);
  if (inSmartFolder() && it != all.end()) {
    presentSmartSheet(*it, it->name);
  }
}

void FilesWindow::removeSmartFolder() {
  if (!inSmartFolder()) {
    return;
  }
  auto all = smart_folders::load();
  std::erase_if(all, [&](const SmartFolder& f) { return f.name == m_smartShown; });
  smart_folders::save(all);
  kLog.info("smart folder removed {}", Private{m_smartShown});
  m_smartShown.clear();
  m_app.tags().configChanged();
  go(fs::path(g_get_home_dir()));
}

void FilesWindow::showPhotos() { m_photosPage->show(); }

bool FilesWindow::inPhotos() const { return m_browser->listingId() == PhotosPage::kListing; }

void FilesWindow::goSmart(const std::string& name) {
  const auto all = smart_folders::load();
  const auto it = std::ranges::find(all, name, &SmartFolder::name);
  if (it == all.end()) {
    return;
  }
  m_smartShown = name;
  const std::string id = "smart:" + name;
  // The title shows at once; the rows land when the search answers (a walk can take a moment).
  if (m_browser->listingId() != id) {
    m_browser->showListing({.id = id, .title = name, .rows = {}, .activatable = true});
  }
  smart_folders::run(
      *it, &m_app.index(), m_alive, [this, id, name](smart_folders::Rows rows) {
        kLog.info("smart folder {}: {} results", Private{name}, rows.size());
        if (m_browser->listingId() == id) {
          m_browser->showListing({.id = id,
                                  .title = name,
                                  .rows = std::move(rows),
                                  .activatable = true});
        }
      });
}

SelectPatternSheet* FilesWindow::patternSheet() const { return m_window.hasSheet() ? m_patternSheet.get() : nullptr; }

void FilesWindow::selectByPattern() {
  std::vector<std::string> names;
  for (const auto& row : m_browser->rows()) {
    names.push_back(row->name);
  }
  m_patternSheet = std::make_shared<SelectPatternSheet>(
      std::move(names), m_lastPattern,
      m_lastPatternRegex ? SelectPatternSheet::Mode::Regex : SelectPatternSheet::Mode::Wildcard,
      [this](const std::vector<std::string>& matches, bool select) {
        m_lastPattern = m_patternSheet->pattern();
        m_lastPatternRegex = m_patternSheet->mode() == SelectPatternSheet::Mode::Regex;
        std::vector<std::string> now;
        for (const auto& row : m_browser->selectedRows()) {
          now.push_back(row->name);
        }
        if (select) {
          for (const std::string& m : matches) {
            if (!std::ranges::contains(now, m)) {
              now.push_back(m);
            }
          }
        } else {
          std::erase_if(now, [&](const std::string& n) { return std::ranges::contains(matches, n); });
        }
        kLog.debug("pattern {} {} matches", select ? "select" : "deselect", matches.size());
        m_browser->selectNames(now);
      },
      [this] { m_window.dismissSheet(); }, [this] { m_window.requestRebuild(); },
      [this](Input& input) { m_window.input().setFocus(input.inputArea()); });
  kLog.debug("pattern sheet open");
  m_window.presentSheet([sheet = m_patternSheet](float scale) { return sheet->build(scale); },
                        [this] { m_window.dismissSheet(); });
}

bool FilesWindow::terminalFocused() const { return m_terminalOpen && m_terminal != nullptr && m_terminal->focused(); }

void FilesWindow::openTerminalHere() {
  const auto paths = selectedPaths();
  const fs::path dir = paths.size() == 1 && selectionIsFolders() ? paths.front() : location();
  if (!openTerminalIn(dir, m_app.loop().wayland().requestActivationToken(m_window.wlSurface(), kTerminalAppId))) {
    showToast(i18n::tr("files.toast.no-terminal"), false);
  }
}

AdminView* FilesWindow::adminHere() const {
  return m_admin != nullptr && AdminView::isAdminListing(m_browser->listingId()) ? m_admin.get() : nullptr;
}

void FilesWindow::openAsAdmin() {
  const auto paths = selectedPaths();
  openAsAdmin(paths.size() == 1 && selectionIsFolders() ? paths.front()
              : adminHere() != nullptr                  ? m_admin->dir()
                                                        : location());
}

void FilesWindow::openAsAdmin(const fs::path& dir) {
  if (adminHere() == nullptr) {
    m_browser->newTab();
  }
  kLog.info("open as administrator {}", dir.string());
  openAdmin(dir);
}

void FilesWindow::syncAdmin() {
  const std::string& id = m_browser->listingId();
  if (AdminView::isAdminListing(id)) {
    if (m_admin == nullptr || m_admin->dir() != AdminView::dirOf(id) || !m_admin->serving()) {
      openAdmin(AdminView::dirOf(id));
    }
    return;
  }
  const auto showsAdmin = [](const FileBrowser* pane) {
    return std::ranges::any_of(pane->tabListingIds(), AdminView::isAdminListing);
  };
  if (m_admin != nullptr && m_admin->serving() && std::ranges::none_of(browsers(), showsAdmin)) {
    m_admin->release();
  }
}

void FilesWindow::openAdmin(const fs::path& dir) {
  if (m_admin == nullptr) {
    m_admin = std::make_unique<AdminView>(AdminView::Host{
        .show =
            [this](FileBrowser::Listing listing, bool navigate) {
              if (navigate || m_browser->listingId() == listing.id) {
                m_browser->showListing(std::move(listing));
              }
            },
        .toast = [this](const std::string& text) { showToast(text, false); },
        .leave = [this](const fs::path& folder) { m_browser->go(folder); },
    });
  }
  m_admin->open(dir);
}

void FilesWindow::openArchive(const fs::path& archive) {
  FileOpsClient* ops = m_app.fileOps();
  if (ops == nullptr) {
    showToast(i18n::tr("files.toast.no-file-ops"), false);
    return;
  }
  ops->listArchive(archive, [this, alive = std::weak_ptr<bool>(m_alive), archive](
                                std::vector<FileOpsClient::ArchiveEntry> entries, const std::string& error,
                                bool passwordNeeded) {
    if (alive.expired()) {
      return;
    }
    if (passwordNeeded) {
      openExtractSheet(archive, ExtractSheet::State::PasswordNeeded);
      return;
    }
    if (!error.empty()) {
      showToast(error, false);
      return;
    }
    m_archive = std::make_unique<ArchiveListing>(archive, entries);
    kLog.debug("archive {} {} items", Private{archive.filename().string()},
               m_archive->itemCount());
    showArchive({});
  });
}

void FilesWindow::showArchive(const fs::path& inner) {
  if (m_archive == nullptr) {
    return;
  }
  FileBrowser::Listing listing = m_archive->listing(inner);
  listing.open = [this](const FileInfo& row) {
    if (m_archive == nullptr) {
      return true;
    }
    const auto in = m_archive->innerOf(row.name);
    if (in.has_value() && m_archive->isFolder(*in)) {
      DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive), next = *in] {
        if (!alive.expired()) {
          showArchive(next);
        }
      });
    }
    return true; // files inside open after Extract (Quick Look inside archives is not built)
  };
  listing.banner = [this, archive = m_archive->archive()](float scale) {
    return m_archive->buildExtractBar(
        scale, [this, archive] { openExtractSheet(archive, ExtractSheet::State::Normal); },
        [this, archive] { extractHere(archive); });
  };
  m_browser->showListing(std::move(listing));
}

void FilesWindow::extractHere(const fs::path& archive) {
  startExtract(archive, {.destination = archive.parent_path(), .password = {}, .showWhenDone = false, .trashArchive = false});
}

void FilesWindow::openExtractSheet(const fs::path& archive, ExtractSheet::State state) {
  std::vector<std::string> top;
  if (m_archive != nullptr && m_archive->archive() == archive) {
    top = m_archive->topNames();
  }
  auto sheet = std::make_shared<ExtractSheet>(
      archive, std::move(top),
      [this, archive](const ExtractSheet::Request& request) {
        m_window.dismissSheet();
        startExtract(archive, request);
      },
      ExtractSheet::ChooseFolder{}, [this] { m_window.dismissSheet(); }, [this] { m_window.requestRebuild(); });
  sheet->setState(state);
  kLog.debug("extract sheet {}", state == ExtractSheet::State::Normal ? "normal" : "password");
  for (const auto& [job, pending] : m_extracts) {
    if (pending.archive == archive) {
      sheet->setDestination(pending.request.destination);
    }
  }
  m_extract = sheet;
  m_window.presentSheet([sheet](float scale) { return sheet->build(scale); }, [this] { m_window.dismissSheet(); });
}

void FilesWindow::startExtract(const fs::path& archive, ExtractSheet::Request request) {
  if (!request.password.empty()) {
    m_archivePassword = request.password;
  }
  startJob(
      "extract", 1,
      [&](FileOpsClient& ops, auto done) { ops.extract(archive, {}, request.destination, request.password, done); },
      [this, archive, request](const std::string& job) {
        m_extracts[job] = PendingExtract{.archive = archive, .request = request};
      });
}

bool FilesWindow::canExtract() const {
  const auto paths = m_browser->selectedPaths();
  return (paths.size() == 1 && ArchiveListing::isArchive(paths.front())) ||
         (m_archive != nullptr && ArchiveListing::isArchiveId(m_browser->listingId()));
}

void FilesWindow::extractSelection(bool here) {
  const auto paths = m_browser->selectedPaths();
  fs::path archive;
  if (paths.size() == 1 && ArchiveListing::isArchive(paths.front())) {
    archive = paths.front();
  } else if (m_archive != nullptr && ArchiveListing::isArchiveId(m_browser->listingId())) {
    archive = m_archive->archive();
  } else {
    return;
  }
  if (here) {
    extractHere(archive);
  } else {
    openExtractSheet(archive, ExtractSheet::State::Normal);
  }
}

void FilesWindow::getInfo(std::vector<fs::path> paths) {
  if (paths.empty()) {
    paths = selectedPaths();
  }
  // No selection: the folder itself (Finder; the background menu).
  if (paths.empty() && !location().empty() && m_browser->listingId().empty()) {
    paths.push_back(location());
  }
  if (paths.empty()) {
    return;
  }
  kLog.debug("get info {} items", paths.size());
  // A sheet with changes still to make outlives its card, and may outlive this window.
  const std::weak_ptr<bool> window = m_alive;
  auto info = std::make_shared<GetInfoSheet>(
      paths, m_app.fileOps(), [this] { m_window.dismissSheet(); },
      [this, window] {
        if (!window.expired()) {
          m_window.requestRebuild();
        }
      },
      [this, window] {
        if (!window.expired()) {
          m_window.invalidate();
        }
      });
  info->setReport([this, window](const std::string& error) {
    if (!window.expired()) {
      showToast(error, false);
    }
  });
  if (adminHere() != nullptr) {
    info->setAdmin([this, window](const GetInfoSheet::AdminChange& change,
                                  std::function<void(const std::string&)> done) {
      if (window.expired()) {
        done(i18n::tr("files.admin.change-failed"));
      } else if (const auto* mode = std::get_if<GetInfoSheet::ModeChange>(&change.what)) {
        m_admin->chmod(change.paths, mode->mode, mode->mask, change.recursive, std::move(done));
      } else {
        const auto& owner = std::get<GetInfoSheet::OwnerChange>(change.what);
        m_admin->chown(change.paths, owner.uid, owner.gid, change.recursive, std::move(done));
      }
    });
  }
  info->setRestore([this](const fs::path& version, const fs::path& folder) {
    // After the click returns: dismissing the sheet destroys the button that called this.
    DeferredCall::callLater([this, version, folder, alive = std::weak_ptr<bool>(m_alive)] {
      if (alive.expired()) {
        return;
      }
      m_window.dismissSheet();
      // Same name in the folder: the conflict sheet asks Replace or Keep Both.
      startJob("restore", 1, [&](FileOpsClient& ops, auto done) { ops.copy({version}, folder, done); });
    });
  });
  if (paths.size() == 1) {
    info->setOpenWithMenu([this](const fs::path& file, float x, float y, std::function<void()> changed) {
      showAlwaysOpenWithMenu(file, x, y, std::move(changed));
    });
  }
  info->setOpen([this](const fs::path& version) {
    GError* error = nullptr;
    if (!app_launch::openUri(uriFor(version), tokenFor(m_app.loop().wayland(), m_window.wlSurface()), &error)) {
      showToast(i18n::tr("files.window.cant-open", "name", version.filename().string()), false);
      kLog.warn("open {}: {}", version.string(), error != nullptr ? error->message : "?");
      g_clear_error(&error);
    }
  });
  // Its last copy goes when the card has left the window.
  const std::shared_ptr<void> card(nullptr, [sheet = std::weak_ptr<GetInfoSheet>(info)](void*) {
    if (const auto left = sheet.lock()) {
      left->dismissed();
    }
  });
  m_window.presentSheet(
      [info, card](float scale) { return info->build(scale); }, [this] { m_window.dismissSheet(); });
}

bool FilesWindow::storageShown() const {
  return std::ranges::any_of(browsers(), [](const FileBrowser* pane) { return pane->listingId() == "storage"; });
}

void FilesWindow::showStorage() {
  if (m_storagePage == nullptr) {
    m_storagePage = std::make_shared<StoragePage>(
        m_app.fileOps(), g_get_home_dir(),
        StoragePage::Actions{
            .rebuild = [this] { m_window.requestRebuild(); },
            .shown = [this] { return storageShown(); },
            .trash =
                [this](const std::string& candidates, std::size_t count, StoragePage::Finished finished) {
                  if (m_app.fileOps() == nullptr) {
                    finished({}, i18n::tr("files.toast.no-file-ops"));
                    return;
                  }
                  startJob("trash", count, [&](FileOpsClient& ops, auto done) {
                    ops.trashOldDownloads(candidates, std::move(done), std::move(finished));
                  });
                },
            .open = [this](const fs::path& folder) { m_browser->jump(folder); },
        });
  }
  const auto page = m_storagePage;
  page->scan();
  m_browser->showListing({.id = "storage", .title = i18n::tr("files.listing.storage"), .rows = {}, .activatable = false,
                          .page = [page](float scale) { return page->build(scale); }});
}

void FilesWindow::askEmptyTrash() {
  forgetTrashDirs();
  // Read again: other apps may have trashed or restored items since the last read.
  loadTrash([this] { presentEmptyTrashSheet(); });
}

void FilesWindow::presentEmptyTrashSheet() {
  const std::size_t count = m_trash.size();
  if (count == 0) {
    return;
  }
  m_window.presentSheet(
      [this, count](float s) {
        auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s, .padding = Tokens::spaceP20 * s,
                               .width = Tokens::componentFilesNameField * s});
        box->addChild(ui::label({.text = i18n::tr("files.trash.confirm-title"), .fontSize = Tokens::typeTitle3.size * s,
                                 .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1)}));
        box->addChild(ui::label({.text = i18n::trp("files.trash.confirm", static_cast<long>(count)),
                                 .fontSize = Style::fontSizeBody * s, .color = colorSpecFromRole(ColorRole::Label2),
                                 .maxLines = 3}));
        auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * s});
        buttons->addChild(ui::button({.text = std::string(i18n::tr("common.actions.cancel")), .fontSize = Style::fontSizeBody * s,
                                      .variant = ButtonVariant::Default, .onClick = [this] { m_window.dismissSheet(); }}));
        buttons->addChild(ui::button({.text = i18n::tr("files.trash.empty-action"), .fontSize = Style::fontSizeBody * s,
                                      .variant = ButtonVariant::Destructive, .onClick = [this] {
                                        m_window.dismissSheet();
                                        emptyTrash();
                                      }}));
        box->addChild(std::move(buttons));
        return box;
      },
      [this] { m_window.dismissSheet(); });
}

std::optional<LinkShare::Device> FilesWindow::galleryPhone() const {
  const auto devices = shareDevices();
  const auto connected = std::ranges::find_if(devices, &LinkShare::Device::connected);
  if (connected != devices.end()) {
    return *connected;
  }
  return devices.empty() ? std::nullopt : std::optional(devices.front());
}

void FilesWindow::photosAction(std::string_view action, float sceneX, float sceneY) {
  if (action == "favourite") {
    toggleStar();
  } else if (action == "share") {
    showShareMenu(sceneX, sceneY, AppWindow::ContextMenuOrigin::Above);
  } else if (action == "paste") {
    pasteEdit();
  } else if (action == "trash") {
    (void)m_app.commands().run("edit.trash");
  }
}

void FilesWindow::galleryAction(std::string_view action, float sceneX, float sceneY) {
  const auto paths = selectedPaths();
  if (paths.size() != 1) {
    return;
  }
  const fs::path& photo = paths.front();
  if (action == "favourite") {
    toggleStar();
  } else if (action == "rotate") {
    // The rewrite and its fsync block under disk load: they run on the file-op thread.
    andromeda::runFileOpAsync([photo] { return rotateJpegClockwise(photo); },
                              [this, alive = std::weak_ptr<bool>(m_alive), photo](bool ok) {
                                if (alive.expired()) {
                                  return;
                                }
                                if (!ok) {
                                  showToast(i18n::tr("files.toast.rotate-failed", "name", photo.filename().string()), false);
                                  return;
                                }
                                m_app.thumbnails().reload(photo.string());
                              });
  } else if (action == "edit") {
    editPhoto(photo);
  } else if (action == "original") {
    photoToOriginal(photo);
  } else if (action == "phone") {
    if (const auto device = galleryPhone()) {
      sendToPhone(device->id, paths);
    }
  } else if (action == "share") {
    showShareMenu(sceneX, sceneY);
  } else if (action == "more") {
    const auto& rows = m_browser->rows();
    const auto hit = std::ranges::find_if(rows, [&](const auto& r) { return m_browser->pathOf(*r) == photo; });
    if (hit != rows.end()) {
      showItemMenu(static_cast<std::size_t>(hit - rows.begin()), sceneX, sceneY, AppWindow::ContextMenuOrigin::Button);
    }
  }
  m_browser->refreshGallery();
}

std::vector<LinkShare::Device> FilesWindow::shareDevices() const {
  LinkShare* link = m_app.linkShare();
  return link != nullptr ? link->devices() : std::vector<LinkShare::Device>{};
}

void FilesWindow::shareTo(const std::string& deviceId) {
  withCopies(m_browser->selectedPaths(), [this, deviceId](std::vector<fs::path> files, const fs::path& folder) {
    sendToPhone(deviceId, std::move(files), folder.empty() ? std::function<void(bool)>() : [folder](bool) {
      BlockingPool::instance().run(folder, [folder] {
        std::error_code ec;
        fs::remove_all(folder, ec);
      });
    });
  });
}

void FilesWindow::sendToPhone(const std::string& deviceId, std::vector<fs::path> paths,
                              std::function<void(bool)> done) {
  LinkShare* link = m_app.linkShare();
  if (link == nullptr) {
    if (done) done(false);
    return;
  }
  std::string name = deviceId;
  for (const auto& d : link->devices()) {
    if (d.id == deviceId) {
      name = d.name;
    }
  }
  // A send with no `done` that is pressed again while its files are looked at does nothing.
  std::pair press{deviceId, paths};
  const bool pressed = !done;
  if (pressed && !m_phoneLooks.insert(press).second) {
    return;
  }
  // The files can be on a mount that does not answer: a worker looks at them. They go also after this window closed.
  BlockingPool::instance().run(paths, [this, link, deviceId, name, paths, press, pressed, done = std::move(done),
                                       alive = std::weak_ptr<bool>(m_alive)]() mutable {
    std::erase_if(paths, [](const fs::path& p) {
      std::error_code ec;
      return !fs::is_regular_file(p, ec); // folders do not go to a phone
    });
    std::uint64_t bytes = 0;
    for (const fs::path& p : paths) {
      std::error_code ec;
      bytes += fs::file_size(p, ec);
    }
    DeferredCall::callLater([this, link, deviceId = std::move(deviceId), name = std::move(name), paths = std::move(paths),
                             press = std::move(press), pressed, bytes, done = std::move(done), alive = std::move(alive)]() mutable {
      if (pressed && !alive.expired()) {
        m_phoneLooks.erase(press);
      }
      if (paths.empty()) {
        if (done) done(false);
        if (!alive.expired()) showToast(i18n::tr("files.toast.phone-folders"), false);
        return;
      }
      link->send(deviceId, paths, [this, link, name, count = paths.size(), bytes, done = std::move(done), alive](
                                      const std::string& transferId, const std::string& error) {
        if (alive.expired() && !done) return;
        kLog.debug("share result {}", error.empty() ? "sent" : error);
        if (!alive.expired()) showToast(error.empty() ? i18n::tr("files.toast.sending", "items", noun(count), "name", name)
                                : i18n::tr("files.toast.send-failed", "name", name, "error", error),
                  false);
        if (error.empty() && !transferId.empty()) {
          const std::string key = "link:" + transferId;
          if (!alive.expired()) {
            m_phoneJobs[key] = FileOpsClient::Job{.path = key, .kind = "send", .state = "running", .totalFiles = count,
                                                .totalBytes = bytes, .destination = fs::path(name)};
            updateJobPill();
          }
          // The phone may decline or have no space: the end of the transfer gets its own toast.
          link->watch(transferId, {.progress = [this, alive, key](std::uint64_t done, std::uint64_t total) {
                                     if (alive.expired()) {
                                       return;
                                     }
                                     if (auto it = m_phoneJobs.find(key); it != m_phoneJobs.end()) {
                                       it->second.doneBytes = done;
                                       it->second.totalBytes = total;
                                       updateJobPill();
                                     }
                                   },
                                   .finished = [this, alive, name, count, key, done](const std::string& status,
                                                                               const std::string&) {
                                     const std::string why = LinkShare::outcome(status, name);
                                     if (done) done(why.empty());
                                     if (alive.expired()) {
                                       return;
                                     }
                                     m_phoneJobs.erase(key);
                                     updateJobPill();
                                     kLog.debug("share finished {}", status);
                                     showToast(why.empty() ? i18n::tr("files.toast.sent", "items", noun(count), "name", name) : why, false);
                                   }});
        } else if (done) {
          done(false);
        }
      });
    });
  });
}

void FilesWindow::showPhone(const std::string& deviceId) {
  LinkShare* link = m_app.linkShare();
  if (link == nullptr) {
    return;
  }
  if (m_phone == nullptr || m_phone->deviceId() != deviceId) {
    const auto alive = std::weak_ptr<bool>(m_alive);
    m_phone = std::make_shared<PhonePage>(
        *link, deviceId,
        PhonePage::Actions{
            .rebuild = [this] { m_window.requestRebuild(); },
            .open =
                [this](const fs::path& path) {
                  // A worker looks whether it is a folder: it can be on a mount that does not answer.
                  BlockingPool::instance().run<bool>(
                      path, m_alive,
                      [path] {
                        std::error_code ec;
                        return fs::is_directory(path, ec);
                      },
                      [this, path, wanted = placeRequest()](bool folder) {
                        if (wanted()) {
                          m_browser->jump(folder ? path : path.parent_path());
                        }
                      }
                  );
                },
            .quickLook = [this](const fs::path& path) { quickLook(path, false); },
            .sendFiles =
                [this, alive, deviceId] {
                  m_app.pickFiles(i18n::tr("files.picker.send-files"), i18n::tr("files.picker.send"), [this, alive, deviceId](std::vector<fs::path> files) {
                    if (!alive.expired() && !files.empty()) {
                      sendToPhone(deviceId, std::move(files));
                    }
                  });
                },
            .showImport = [this](std::shared_ptr<PhonePage> page) { showPhoneImport(std::move(page)); },
            .toast = [this](const std::string& text) { showToast(text, false); },
            .chooseFolder =
                [this, alive](std::function<void(const fs::path&)> chosen) {
                  m_app.pickFiles(i18n::tr("files.picker.import-to"), i18n::tr("files.picker.choose"), [alive, chosen = std::move(chosen)](std::vector<fs::path> picked) {
                    if (!alive.expired() && !picked.empty()) {
                      chosen(picked.front());
                    }
                  }, true);
                },
        });
  }
  m_phone->load();
  const LinkShare::Device* d = link->device(deviceId);
  kLog.info("phone page {}", deviceId);
  m_browser->showListing({.id = "phone:" + deviceId, .title = d != nullptr ? d->name : i18n::tr("files.listing.phone"), .rows = {},
                          .activatable = false, .page = [page = m_phone](float scale) { return page->build(scale); }});
}

void FilesWindow::showPhoneImport(std::shared_ptr<PhonePage> page) {
  if (page != nullptr) {
    m_phone = std::move(page); // the page that asked: Back may show an older phone's page
  }
  if (m_phone == nullptr) {
    return;
  }
  kLog.info("phone import view {}", m_phone->deviceId());
  m_browser->showListing({.id = "phone-import:" + m_phone->deviceId(), .title = i18n::tr("files.listing.import"), .rows = {}, .activatable = false,
                          .page = [page = m_phone](float scale) { return page->buildImport(scale); }});
}

void FilesWindow::phonePick(std::size_t index) {
  if (m_phone != nullptr) {
    m_phone->pick(index);
  }
}

void FilesWindow::phoneImport(bool all) {
  if (m_phone != nullptr) {
    m_phone->import(all);
  }
}

void FilesWindow::shareByEmail() {
  withCopies(m_browser->selectedPaths(), [this](const std::vector<fs::path>& files, const fs::path&) {
    if (const std::string error = share::sendByEmail(files); !error.empty()) {
      showToast(error, false);
    }
  });
}

void FilesWindow::askNewVault(const std::string& name) { presentVaultSheet(VaultSheet::Mode::Create, name); }

void FilesWindow::askUnlockVault(const std::string& name) {
  const Vaults::Vault* vault = m_app.vaults().find(name);
  if (vault == nullptr) {
    return;
  }
  if (Vaults::unlocked(*vault)) {
    go(vault->mount);
    return;
  }
  presentVaultSheet(VaultSheet::Mode::Unlock, name);
}

void FilesWindow::presentVaultSheet(VaultSheet::Mode mode, const std::string& name) {
  const auto close = [this, alive = std::weak_ptr<bool>(m_alive)] {
    m_window.dismissSheet();
    DeferredCall::callLater([this, alive] {
      if (!alive.expired()) {
        m_vaultSheet.reset();
      }
    });
  };
  // gocryptfs answers after the sheet may be gone: the result finds it through a weak pointer.
  auto self = std::make_shared<std::weak_ptr<VaultSheet>>();
  auto sheet = std::make_shared<VaultSheet>(
      mode, name,
      [this, mode, self, alive = std::weak_ptr<bool>(m_alive)](const std::string& vaultName,
                                                                const std::string& password) {
        auto done = [this, self, alive, vaultName](const std::string& error) {
          if (alive.expired()) {
            return;
          }
          auto live = self->lock();
          if (!error.empty()) {
            if (live != nullptr) {
              live->setError(error);
            }
            return;
          }
          if (live != nullptr && live == m_vaultSheet) {
            m_window.dismissSheet();
            m_vaultSheet.reset();
          }
          buildPlaces(); // the sidebar shows the vault open
          if (const Vaults::Vault* vault = m_app.vaults().find(vaultName)) {
            go(vault->mount);
          }
        };
        if (mode == VaultSheet::Mode::Create) {
          m_app.vaults().create(vaultName, password, std::move(done));
        } else if (const Vaults::Vault* vault = m_app.vaults().find(vaultName)) {
          m_app.vaults().unlock(*vault, password, std::move(done));
        }
      },
      close, [this] { m_window.requestRebuild(); }, &m_window.input());
  *self = sheet;
  m_vaultSheet = sheet;
  m_window.presentSheet([sheet](float scale) { return sheet->build(scale); }, close);
}

void FilesWindow::mountDrive(const std::string& id) {
  Drives* drives = m_app.drives();
  if (drives == nullptr) {
    return;
  }
  auto alive = std::weak_ptr<bool>(m_alive);
  const std::vector<Drives::Drive> list = drives->list();
  const auto drive = std::ranges::find(list, id, &Drives::Drive::id);
  if (drive != list.end() && drive->encrypted && !drive->device.empty()) {
    // The passphrase first, then udisks unlocks and mounts; a wrong one stays in the sheet with its error.
    kLog.debug("drive asks password for {}", Private{drive->name});
    auto self = std::make_shared<std::weak_ptr<VaultSheet>>();
    const auto close = [this] {
      m_window.dismissSheet();
      DeferredCall::callLaterIfAlive(m_alive, [this] { m_vaultSheet.reset(); });
    };
    auto sheet = std::make_shared<VaultSheet>(
        VaultSheet::Mode::Unlock, drive->name,
        [this, alive, self, device = drive->device](const std::string&, const std::string& password) {
          Drives::unlock(device, password, [this, alive, self](const fs::path& root, const std::string& error) {
            if (alive.expired()) {
              return;
            }
            auto live = self->lock();
            if (!error.empty()) {
              if (live != nullptr) {
                live->setError(error);
              } else {
                showToast(i18n::tr("files.drive.cant-open", "error", error), false);
              }
              return;
            }
            if (live != nullptr && live == m_vaultSheet) {
              m_window.dismissSheet();
              m_vaultSheet.reset();
            }
            refreshPlaces();
            go(root);
          });
        },
        close, [this] { m_window.requestRebuild(); }, &m_window.input());
    *self = sheet;
    m_vaultSheet = sheet;
    m_window.presentSheet([sheet](float scale) { return sheet->build(scale); }, close);
    return;
  }
  drives->mount(
      id,
      // An encrypted drive asks for its passphrase in the Unlock sheet; Cancel answers no password.
      [this, alive](const std::string& name, const std::string&, std::function<void(const std::string*)> answer) {
        if (alive.expired()) {
          answer(nullptr);
          return;
        }
        auto reply = std::make_shared<std::function<void(const std::string*)>>(std::move(answer));
        const auto close = [this, reply] {
          if (*reply) {
            (*reply)(nullptr);
            *reply = nullptr;
          }
          m_window.dismissSheet();
          DeferredCall::callLaterIfAlive(m_alive, [this] { m_vaultSheet.reset(); });
        };
        m_vaultSheet = std::make_shared<VaultSheet>(
            VaultSheet::Mode::Unlock, name,
            [this, reply](const std::string&, const std::string& password) {
              if (*reply) {
                (*reply)(&password);
                *reply = nullptr;
              }
              m_window.dismissSheet();
              DeferredCall::callLaterIfAlive(m_alive, [this] { m_vaultSheet.reset(); });
            },
            close, [this] { m_window.requestRebuild(); }, &m_window.input());
        m_window.presentSheet([sheet = m_vaultSheet](float scale) { return sheet->build(scale); }, close);
      },
      [this, alive](const fs::path& root, const std::string& error) {
        if (alive.expired() || error == "cancelled") {
          return;
        }
        if (!error.empty()) {
          showToast(i18n::tr("files.drive.cant-open", "error", error), false);
          return;
        }
        refreshPlaces();
        go(root);
      });
}

fs::path FilesWindow::importSource() const {
  // The DCIM folder of the drive shown now: at the location, under it, or above it.
  const fs::path here = location();
  if (fs::path around = enclosingDcim(here); !around.empty()) {
    return around;
  }
  return m_import.here == here ? m_import.dcim : fs::path{};
}

// A DCIM under the location takes a listing, which can wait on a mount, and the commands ask on every key and click: a
// worker looks when the folder or the names in it change, and the menu bar follows its answer.
void FilesWindow::lookForImport() {
  const fs::path here = location();
  if (m_picker || here.empty() || !enclosingDcim(here).empty()) {
    return;
  }
  const std::uint64_t names = m_browser->namesRevision();
  if (!m_import.again && m_import.names == names && (m_import.looking == here || m_import.here == here)) {
    return;
  }
  m_import.names = names;
  if (m_import.looking == here) {
    m_import.again = true;
    return;
  }
  m_import.looking = here;
  m_import.again = false;
  BlockingPool::instance().run<fs::path>(
      here, m_alive, [here] { return PhotoImport::dcim(here); },
      [this, here, ticket = m_import.request.begin()](const fs::path& dcim) {
        if (!m_import.request.current(ticket)) {
          return;
        }
        m_import.looking.reset();
        const fs::path before = importSource();
        m_import.here = here;
        m_import.dcim = dcim;
        if (const fs::path now = importSource(); now != before) {
          kLog.debug("import source {}", Private{now.string()});
          m_window.syncMenuBar();
        }
        if (m_import.again) {
          lookForImport();
        }
      });
}

void FilesWindow::importPhotos() {
  const fs::path dcim = importSource();
  if (dcim.empty()) {
    return;
  }
  const fs::path dest = PhotoImport::destination();
  // A card of thousands of photos takes a while to walk, a slow card longer, and the pictures folder can be on a
  // mount: the scan and the new folder run on a worker.
  const std::vector<fs::path> paths{dcim, dest};
  BlockingPool::instance().run(paths, [this, dcim, dest, imports = m_app.imports(), alive = std::weak_ptr<bool>(m_alive)] {
    std::vector<fs::path> files = imports.pending(dcim);
    if (!files.empty()) {
      std::error_code ec;
      fs::create_directories(dest, ec);
    }
    DeferredCall::callLater([this, dcim, dest, files = std::move(files), alive]() mutable {
      if (!alive.expired()) {
        importFiles(dcim, dest, std::move(files));
      }
    });
  });
}

void FilesWindow::importFiles(const fs::path& dcim, const fs::path& dest, std::vector<fs::path> files) {
  kLog.debug("import {} new files from {}", files.size(), dcim.string());
  if (files.empty()) {
    showToast(i18n::tr("files.toast.photos-imported"), false);
    return;
  }
  startJob(
      "import", files.size(), [&](FileOpsClient& ops, auto done) { ops.copy(files, dest, done); },
      {}, {},
      // Also after this window closed: the copy goes on without it.
      [app = &m_app, files, dest](const FileOpsClient::Job* job) {
        if (job != nullptr && job->state == "done") {
          app->rememberImport(files, dest);
        }
      });
}

std::string FilesWindow::formatTarget() const {
  // Removable drives only: Format never offers the system or home drive.
  // The drive whose mount point holds the location: whole path components only (/run/media/u/USB never matches
  // /run/media/u/USB1), and the deepest mount wins (a drive mounted inside another).
  const std::string here = location().lexically_normal().string();
  const std::vector<Volume>& volumes = m_app.volumes();
  const Volume* best = nullptr;
  for (const Volume& v : volumes) {
    const std::string mount = v.mountPoint.lexically_normal().string();
    const bool inside = here == mount || here.starts_with(mount.ends_with('/') ? mount : mount + "/");
    // At the same mount (an encrypted drive lists its device and its unlocked mapper), the removable one counts.
    const std::size_t bestSize = best != nullptr ? best->mountPoint.lexically_normal().string().size() : 0;
    if (inside && (best == nullptr || mount.size() > bestSize || (mount.size() == bestSize && v.removable))) {
      best = &v;
    }
  }
  return best != nullptr && best->removable ? Drives::deviceOf(best->mountPoint) : std::string();
}

void FilesWindow::askFormat() {
  const std::string device = formatTarget();
  if (device.empty() || m_formatBusy) {
    return;
  }
  const std::vector<std::string> types = Drives::formats();
  if (types.empty()) {
    showToast(i18n::tr("files.toast.no-format-tools"), false);
    return;
  }
  const std::optional<Drives::Identity> drive = Drives::identify(device);
  if (!drive.has_value()) {
    showToast(i18n::tr("files.drive.unknown"), false);
    return;
  }
  m_formatName = location().filename().string();
  m_formatDevice = device;
  m_formatDrive = *drive;
  m_formatTypes = types;
  m_formatType = 0;
  m_formatError.clear();
  m_formatBusy = false;
  // Lives as long as the window keeps this sheet's builder: a sheet that replaces it (a job's conflict) ends it.
  auto shown = std::make_shared<bool>(true);
  m_formatSheet = shown;
  static const std::map<std::string, std::string> kLabels{{"exfat", "files.fs.exfat"},
                                                          {"vfat", "files.fs.vfat"},
                                                          {"ntfs", "files.fs.ntfs"},
                                                          {"ext4", "files.fs.ext4"}};
  m_window.presentSheet(
      [this, device, types, shown](float s) {
        auto sheet = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s,
                                 .padding = Tokens::componentDialogPadding * s,
                                 .width = Tokens::componentDialogWidth * s});
        sheet->addChild(ui::label({.text = i18n::tr("files.erase.title", "name", m_formatName),
                                   .fontSize = Tokens::typeTitle3.size * s, .fontWeight = FontWeight::SemiBold,
                                   .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                                   .ellipsize = TextEllipsize::Middle}));
        sheet->addChild(ui::label({.text = i18n::tr("files.erase.body", "device", device),
                                   .fontSize = Style::fontSizeCaption * s, .color = colorSpecFromRole(ColorRole::Label2),
                                   .maxLines = 2}));
        sheet->addChild(ui::input({.value = m_formatName, .placeholder = i18n::tr("files.erase.name"),
                                   .fontSize = Style::fontSizeBody * s, .controlHeight = Style::controlHeight * s,
                                   .onChange = [this](const std::string& v) { m_formatName = v; }}));
        std::vector<std::string> options;
        for (const std::string& t : types) {
          options.push_back(kLabels.contains(t) ? i18n::tr(kLabels.at(t)) : t);
        }
        sheet->addChild(ui::select({.options = options, .selectedIndex = m_formatType,
                                    .fontSize = Style::fontSizeBody * s, .controlHeight = Style::controlHeight * s,
                                    .onSelectionChanged = [this](std::size_t i, std::string_view) { m_formatType = i; }}));
        if (!m_formatError.empty()) {
          sheet->addChild(ui::label({.text = m_formatError, .fontSize = Style::fontSizeCaption * s,
                                     .color = colorSpecFromRole(ColorRole::DangerText), .maxLines = 3}));
        }
        auto footer = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * s});
        // The sheet stays until the erase ends, so its completion closes this sheet and no other.
        footer->addChild(ui::button({.text = std::string(i18n::tr("common.actions.cancel")), .enabled = !m_formatBusy,
                                     .variant = ButtonVariant::Default,
                                     .onClick = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { closeFormatSheet(); }); }}));
        footer->addChild(ui::button({.text = i18n::tr(m_formatBusy ? "files.erase.erasing" : "files.erase.erase"), .enabled = !m_formatBusy,
                                     .variant = ButtonVariant::Destructive, .onClick = [this] { eraseDrive(); }}));
        sheet->addChild(std::move(footer));
        return sheet;
      },
      [this] {
        if (!m_formatBusy) {
          closeFormatSheet();
        }
      });
}

void FilesWindow::closeFormatSheet() {
  m_formatDevice.clear();
  // The leaving sheet keeps its builder for a moment: forget it, so nothing takes it for an open one.
  if (!std::exchange(m_formatSheet, {}).expired()) {
    m_window.dismissSheet();
  }
}

void FilesWindow::checkFormatDrive() {
  // After a failed erase the sheet stays with its error; the next press compares again.
  if (m_formatDevice.empty() || m_formatSheet.expired() || m_formatBusy || !m_formatError.empty()) {
    return;
  }
  BlockingPool::instance().run([this, device = m_formatDevice, wanted = m_formatDrive, sheet = m_formatSheet,
                                alive = std::weak_ptr<bool>(m_alive)] {
    if (Drives::identify(device) == wanted) {
      return;
    }
    DeferredCall::callLaterIfAlive(alive, [this, sheet] {
      if (!m_formatBusy && !sheet.expired() && sheet.lock() == m_formatSheet.lock()) {
        closeFormatSheet();
        showToast(i18n::tr("files.erase.changed"), false);
      }
    });
  });
}

void FilesWindow::eraseDrive() {
  if (m_formatBusy || m_formatDevice.empty() || m_formatSheet.expired() || m_formatTypes.empty()) {
    return;
  }
  m_formatBusy = true;
  m_window.requestRebuild();
  go(g_get_home_dir()); // the window's own folder watch would keep the drive busy
  Drives::format(m_formatDevice, m_formatDrive, m_formatTypes[std::min(m_formatType, m_formatTypes.size() - 1)],
                 m_formatName, [this, alive = std::weak_ptr<bool>(m_alive)](const std::string& error, bool changed) {
                   if (alive.expired()) {
                     return;
                   }
                   m_formatBusy = false;
                   if (changed) {
                     closeFormatSheet();
                     showToast(i18n::tr("files.erase.changed"), false);
                   } else if (error.empty()) {
                     closeFormatSheet();
                     showToast(i18n::tr("files.erase.done", "name", m_formatName), false);
                     refreshPlaces();
                   } else if (m_formatSheet.expired()) {
                     showToast(error, false); // the sheet that would show it was replaced
                   } else {
                     m_formatError = error;
                     m_window.requestRebuild();
                   }
                 });
}

void FilesWindow::submitSheetPassword(const std::string& password) {
  if (m_vaultSheet != nullptr) {
    m_vaultSheet->submitPassword(password);
  }
}

void FilesWindow::lockVault(const std::string& name) {
  const Vaults::Vault* vault = m_app.vaults().find(name);
  if (vault == nullptr) {
    return;
  }
  // Out of the vault first: the window's own folder watch would keep the mount busy.
  if (location().string().starts_with(vault->mount.string())) {
    go(g_get_home_dir());
  }
  m_app.vaults().lock(*vault, [this, alive = std::weak_ptr<bool>(m_alive), name](const std::string& error) {
    if (alive.expired()) {
      return;
    }
    if (!error.empty()) {
      showToast(i18n::tr("files.vault.cant-lock", "name", name, "error", error), false);
    }
    buildPlaces();
  });
}

void FilesWindow::confirmRemoval(const std::string& question, const std::string& body, const std::string& button, std::function<void()> run) {
  m_window.presentSheet(
      [this, question, body, button, run = std::move(run)](float s) {
        auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s, .padding = Tokens::spaceP20 * s,
                               .width = Tokens::componentFilesNameField * s});
        box->addChild(ui::label({.text = question,
                                 .fontSize = Tokens::typeTitle3.size * s, .fontWeight = FontWeight::SemiBold,
                                 .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 2}));
        box->addChild(ui::label({.text = body,
                                 .fontSize = Style::fontSizeBody * s, .color = colorSpecFromRole(ColorRole::Label2),
                                 .maxLines = 3}));
        auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * s});
        buttons->addChild(ui::button({.text = std::string(i18n::tr("common.actions.cancel")), .fontSize = Style::fontSizeBody * s,
                                      .variant = ButtonVariant::Default, .onClick = [this] { m_window.dismissSheet(); }}));
        buttons->addChild(ui::button({.text = button, .fontSize = Style::fontSizeBody * s,
                                      .variant = ButtonVariant::Destructive, .onClick = [this, run] {
                                        m_window.dismissSheet();
                                        run();
                                      }}));
        box->addChild(std::move(buttons));
        return box;
      },
      [this] { m_window.dismissSheet(); });
}

void FilesWindow::deleteSelection() {
  const auto paths = selectedPaths();
  if (m_app.settings().askDelete || adminHere() != nullptr) {
    askDeleteSelection();
  } else if (!paths.empty()) {
    startJob("delete", paths.size(), [&](FileOpsClient& ops, auto done) { ops.remove(paths, done); });
  }
}

void FilesWindow::askDeleteSelection() {
  auto paths = m_browser->selectedPaths();
  if (paths.empty()) {
    return;
  }
  const std::string what = paths.size() == 1 ? i18n::tr("files.delete.confirm-one", "name", paths.front().filename().string())
                                                  : i18n::trp("files.delete.confirm-many", static_cast<long>(paths.size()));
  kLog.debug("ask delete {} items", paths.size());
  confirmRemoval(what, i18n::tr("files.delete.body"), i18n::tr("files.delete.button"), [this, paths] {
    if (AdminView* admin = adminHere()) {
      admin->remove(paths);
      return;
    }
    startJob("delete", paths.size(), [&](FileOpsClient& ops, auto done) { ops.remove(paths, done); });
  });
}

void FilesWindow::emptyTrash() {
  // Each item and its .trashinfo go for good (the user confirmed); no undo. Read again: "empty" means what is there now.
  loadTrash([this] {
    std::vector<fs::path> paths;
    for (const TrashItem& item : m_trash) {
      paths.push_back(item.trashDir / "files" / item.name);
      paths.push_back(item.trashDir / "info" / (item.name + ".trashinfo"));
    }
    if (paths.empty()) {
      return;
    }
    startJob("empty-trash", m_trash.size(), [&](FileOpsClient& ops, auto done) { ops.remove(paths, done); });
  });
}

void FilesWindow::makeLink() {
  const std::vector<fs::path> sources = selectedPaths();
  startJob("link", sources.size(), [&](FileOpsClient& ops, auto done) { ops.link(sources, location(), done); });
}

void FilesWindow::compressSelection() {
  const auto paths = m_browser->selectedPaths();
  if (paths.empty()) {
    return;
  }
  auto sheet = std::make_shared<CompressSheet>(
      paths,
      [this, paths](const fs::path& destination, const std::string& format, const std::string& password,
                    std::uint64_t volumeSize) {
        m_window.dismissSheet();
        startJob("compress", paths.size(), [&](FileOpsClient& ops, auto done) {
          ops.compress(paths, destination, format, password, volumeSize, done);
        });
      },
      [this] { m_window.dismissSheet(); }, [this] { m_window.requestRebuild(); });
  m_compress = sheet;
  m_window.presentSheet([sheet](float scale) { return sheet->build(scale); }, [this] { m_window.dismissSheet(); });
}

void FilesWindow::goThisPc() {
  m_app.readPlaceFacts(); // free space moves
  m_browser->showListing(thisPcListing());
}

FileBrowser::Listing FilesWindow::thisPcListing() {
  ThisPcOptions options{.folders = {}, .volumes = m_app.volumes(), .extra = {}, .open = {}};
  for (const auto& [dir, label] : {std::pair{G_USER_DIRECTORY_DESKTOP, "files.places.desktop"}, {G_USER_DIRECTORY_DOCUMENTS, "files.places.documents"},
                                   {G_USER_DIRECTORY_DOWNLOAD, "files.places.downloads"}, {G_USER_DIRECTORY_PICTURES, "files.places.pictures"},
                                   {G_USER_DIRECTORY_MUSIC, "files.places.music"}, {G_USER_DIRECTORY_VIDEOS, "files.places.videos"}}) {
    const char* path = g_get_user_special_dir(dir);
    if (path != nullptr && std::string_view(path) != g_get_home_dir()) {
      options.folders.push_back({.label = i18n::tr(label), .path = path, .art = {}, .caption = {}});
    }
  }
  const std::size_t trash = m_trash.size();
  options.extra.push_back({.label = i18n::tr("files.listing.storage"), .path = {}, .art = "drive", .caption = i18n::tr("files.places.storage-caption")});
  options.extra.push_back({.label = i18n::tr("files.listing.network"), .path = {}, .art = "network", .caption = i18n::tr("files.places.network-caption")});
  options.extra.push_back({.label = i18n::tr("files.listing.trash"), .path = {}, .art = "trash",
                           .caption = trash == 0 ? i18n::tr("files.places.empty") : i18n::trp("files.places.items", static_cast<long>(trash))});
  options.open = [this, alive = std::weak_ptr<bool>(m_alive)](const ThisPcPlace& place) {
    // Deferred: the page that holds the clicked cell goes away with the jump.
    DeferredCall::callLater([this, alive, place] {
      if (alive.expired()) {
        return;
      }
      if (place.label == i18n::tr("files.listing.storage")) {
        showStorage();
      } else if (place.label == i18n::tr("files.listing.network")) {
        goNetwork();
      } else if (place.path.empty()) {
        goTrash();
      } else {
        m_browser->jump(place.path);
      }
    });
  };
  return {.id = "this-pc", .title = i18n::tr("files.listing.this-pc"), .rows = {}, .activatable = false,
          .page = [options = std::move(options)](float scale) { return buildThisPc(scale, options); }};
}

void FilesWindow::goNetwork() {
  if (m_network == nullptr) {
    m_network = std::make_shared<NetworkPage>(NetworkPage::Actions{
        .rebuild = [this] { rebuild(); },
        .open = [this](const fs::path& path) { m_browser->jump(path); },
        .connect = [this](const std::string& address) { openConnect(address); },
    });
    m_network->start();
  }
  m_browser->showListing({.id = "network", .title = i18n::tr("files.listing.network"), .rows = {}, .activatable = false,
                          .page = [net = m_network](float scale) { return net->build(scale); }});
}

void FilesWindow::openConnect(const std::string& address) {
  if (m_network == nullptr) {
    goNetwork();
  }
  // A fresh sheet never accepts a host key on its first Connect.
  m_network->forgetQuestion();
  // Closing drops the window's reference after this callback (the sheet runs it), so a late mount result finds no
  // sheet and touches nothing that shows now.
  const auto close = [this, alive = std::weak_ptr<bool>(m_alive)] {
    m_window.dismissSheet();
    DeferredCall::callLater([this, alive] {
      if (!alive.expired()) {
        m_connect.reset();
      }
    });
  };
  // The sheet hears the mount result through a weak pointer: closing it first must not crash the callback.
  auto self = std::make_shared<std::weak_ptr<ConnectSheet>>();
  auto sheet = std::make_shared<ConnectSheet>(
      address,
      [this, net = m_network, self](const ServerUrl& url, const std::string& user, const std::string& password,
                                    bool remember, bool reconnect) {
        net->mount(url, user, password, remember, [this, self, user, net](const std::string& error, bool needsPassword) {
          auto live = self->lock();
          if (live == nullptr || live != m_connect) {
            return;
          }
          if (error.empty()) {
            m_window.dismissSheet();
            m_connect.reset();
          } else if (needsPassword) {
            live->askPassword(user, error);
          } else if (net->questionPending()) {
            live->setQuestion(error);
          } else {
            live->setError(error);
          }
        }, reconnect);
      },
      close, [this] { m_window.requestRebuild(); });
  *self = sheet;
  m_connect = sheet;
  m_window.presentSheet([sheet](float scale) { return sheet->build(scale); }, close);
}

void FilesWindow::openPathField(const std::string& initial) {
  // Go to Folder (mockup §13: Ctrl+L, or "/" or "~" typed in the list): a path with folder completion. Tab takes the
  // shared start of the matches; Enter opens a folder, reveals a file, or in a Save picker fills folder and name.
  m_pathText = initial.empty() ? location().string() + "/" : initial;
  m_pathError.clear();
  m_pathPick = -1;
  m_pathSubmit.cancel();
  if (headerPath()) {
    // In place, at once: the next letters typed belong to the field.
    showPathField(initial.empty());
    return;
  }
  // Lives as long as the window keeps this sheet's builder: however the sheet goes, a pending Go goes with it.
  auto shown = std::make_shared<bool>(true);
  m_pathSheet = shown;
  m_window.presentSheet([this, shown](float s) { return buildPathSheet(s); }, [this] { m_window.dismissSheet(); });
}

void FilesWindow::showPathField(bool selectAll) {
  m_window.input().setFocus(nullptr); // the search gives the header back when it loses the keys
  m_pathEditing = true;
  m_pathSelectAll = selectAll;
  kLog.debug("path field open {}", Private{m_pathText});
  m_window.refreshTitleSlot();
  focusPathField();
}

std::string FilesWindow::absolutePathText() const {
  // "~" is home; anything not absolute is under the current folder (never the process directory).
  if (m_pathText.starts_with("~")) {
    return std::string(g_get_home_dir()) + m_pathText.substr(1);
  }
  if (!m_pathText.starts_with("/")) {
    return (location() / m_pathText).string();
  }
  return m_pathText;
}

std::vector<std::string> FilesWindow::pathMatches() {
  const std::string text = absolutePathText();
  const std::size_t slash = text.rfind('/');
  if (slash == std::string::npos) {
    return {};
  }
  const fs::path dir = text.substr(0, slash + 1);
  const std::string prefix = TypeAhead::fold(text.substr(slash + 1));
  // One listing per folder typed: a folder on a hung mount blocks only its own worker, never the next folder.
  if (dir != m_pathListDir && dir != m_pathListAsked) {
    m_pathListAsked = dir;
    BlockingPool::instance().run(dir, [this, dir, alive = std::weak_ptr<bool>(m_alive)] {
      std::vector<std::string> names;
      std::error_code ec;
      std::size_t read = 0;
      for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
           !ec && it != end && names.size() < kPathMatchScan && read++ < 16 * kPathMatchScan; it.increment(ec)) {
        std::error_code entry; // its own code: a broken link must not end the walk
        if (it->is_directory(entry)) {
          names.push_back(it->path().filename().string());
        }
      }
      DeferredCall::callLater([this, dir, names = std::move(names), alive]() mutable {
        if (alive.expired() || dir != m_pathListAsked) {
          return;
        }
        m_pathListDir = dir;
        m_pathListNames = std::move(names);
        refreshPathMatches();
      });
    });
  }
  std::vector<std::string> out;
  if (dir != m_pathListDir) {
    return out;
  }
  for (const std::string& name : m_pathListNames) {
    if (!(name.starts_with('.') && !prefix.starts_with('.')) && TypeAhead::fold(name).starts_with(prefix)) {
      out.push_back((dir / name).string() + "/");
    }
  }
  std::ranges::sort(out);
  out.resize(std::min(out.size(), kPathMatchesShown));
  return out;
}

void FilesWindow::refreshPathMatches() {
  if (!headerPath()) {
    m_window.requestRebuild(); // the sheet draws them
    return;
  }
  if (!m_pathEditing) {
    return;
  }
  const std::vector<std::string> matches = pathMatches();
  m_pathPick = std::min(m_pathPick, static_cast<int>(matches.size()) - 1);
  if (matches.empty() && m_pathError.empty()) {
    m_window.setTitlePanel(nullptr);
    return;
  }
  // Rows as in a menu: 32 high, r8, the chosen one filled. A press keeps the keys in the field (rows take no focus).
  const float s = m_window.uiScale();
  auto panel = ui::column({.align = FlexAlign::Stretch, .padding = Tokens::spaceP4 * s,
                           .fill = colorSpecFromRole(ColorRole::Popover), .radius = Style::scaledRadius(Tokens::radiusR12, s),
                           .border = colorSpecFromRole(ColorRole::Stroke), .borderWidth = 0.5F * s, .clipChildren = true});
  if (!m_pathError.empty()) {
    auto row = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s, .height = Tokens::sizeControlM * s});
    row->addChild(ui::label({.text = m_pathError, .fontSize = Style::fontSizeBody * s,
                             .color = colorSpecFromRole(ColorRole::DangerText), .maxLines = 1,
                             .ellipsize = TextEllipsize::End, .flexGrow = 1.0F}));
    panel->addChild(std::move(row));
  }
  const std::string home = std::string(g_get_home_dir()) + "/";
  for (std::size_t i = 0; i < matches.size(); ++i) {
    const bool on = static_cast<int>(i) == m_pathPick;
    const auto open = [this, match = matches[i], alive = std::weak_ptr<bool>(m_alive)] {
      DeferredCall::callLater([this, match, alive] {
        if (!alive.expired() && m_pathEditing) {
          m_pathText = match;
          submitPath();
        }
      });
    };
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .paddingH = Tokens::spaceP8 * s,
                        .fill = on ? colorSpecFromRole(ColorRole::Fill2) : clearColorSpec(),
                        .radius = Style::scaledRadius(Tokens::radiusR8, s), .height = Tokens::sizeControlM * s,
                        .onClick = open, .hoverFill = colorSpecFromRole(ColorRole::Fill1)});
    row->addChild(ui::glyph({.glyph = std::string("folder"), .glyphSize = Tokens::sizeSymbol * s,
                             .color = colorSpecFromRole(ColorRole::Label2)}));
    row->addChild(ui::label({.text = matches[i].starts_with(home) ? "~/" + matches[i].substr(home.size()) : matches[i],
                             .fontSize = Style::fontSizeBody * s, .color = colorSpecFromRole(ColorRole::Label1),
                             .maxLines = 1, .ellipsize = TextEllipsize::Middle, .flexGrow = 1.0F}));
    panel->addChild(std::move(row));
  }
  kLog.debug("path matches {}", matches.size());
  m_window.setTitlePanel(std::move(panel));
}

std::unique_ptr<Node> FilesWindow::buildPathField(float s) {
  constexpr float kFieldWidth = 480.0F; // asked for; a narrower header gives up to half its free width
  auto slot = std::make_unique<PathFieldSlot>(kFieldWidth * s);
  slot->setAlign(FlexAlign::Stretch);
  m_browser->releaseHeaderPath();
  auto field = ui::input({
      .out = &m_pathInput,
      .value = m_pathText,
      .placeholder = std::string("/path/to/folder"),
      .fontSize = Style::fontSizeBody * s,
      .controlHeight = Tokens::sizeControlM * s,
      .invalid = !m_pathError.empty(),
      .flexGrow = 1.0F,
      .onChange =
          [this](const std::string& text) {
            m_pathText = text;
            m_pathError.clear();
            m_pathPick = -1;
            m_pathSubmit.cancel();
            if (m_pathInput != nullptr) {
              m_pathInput->setInvalid(false);
            }
            refreshPathMatches();
          },
      .onSubmit =
          [this](const std::string&) {
            DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
              if (alive.expired() || !m_pathEditing) {
                return;
              }
              if (const auto matches = pathMatches(); m_pathPick >= 0 && static_cast<std::size_t>(m_pathPick) < matches.size()) {
                m_pathText = matches[static_cast<std::size_t>(m_pathPick)];
              }
              submitPath();
            });
          },
      .onKeyEvent =
          [this](std::uint32_t sym, std::uint32_t modifiers) {
            if ((modifiers & (KeyMod::Ctrl | KeyMod::Alt)) != 0) {
              return false;
            }
            if (sym == XKB_KEY_Escape) {
              DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
                if (!alive.expired()) {
                  closePathField(true);
                }
              });
              return true;
            }
            if (sym == XKB_KEY_Tab) {
              completePath();
              return true;
            }
            if (sym == XKB_KEY_Down || sym == XKB_KEY_Up) {
              const int count = static_cast<int>(pathMatches().size());
              m_pathPick = std::clamp(m_pathPick + (sym == XKB_KEY_Down ? 1 : -1), -1, count - 1);
              refreshPathMatches();
              return true;
            }
            return false;
          },
      .onFocusLoss =
          [this] {
            // A window rebuild takes the field away and builds it again: only a real blur puts the path back.
            if (InputDispatcher::inSceneTeardown()) {
              return;
            }
            DeferredCall::callLater([this, field = m_pathInput, alive = std::weak_ptr<bool>(m_alive)] {
              if (!alive.expired() && m_pathEditing && field == m_pathInput) {
                closePathField(false);
              }
            });
          },
      .configure =
          [](Input& input) {
            input.inputArea()->setCapturesTab(true);
            input.inputArea()->setCapturesAllKeys(true); // letters are text, not the window's type-ahead
          },
  });
  // A window rebuild builds the field again without its focus and its suggestions: both come back once it is in the scene.
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
    if (!alive.expired() && m_pathInput != nullptr && !m_pathInput->inputArea()->focused()) {
      focusPathField();
    }
  });
  slot->addChild(std::move(field));
  return slot;
}

void FilesWindow::focusPathField() {
  if (!m_pathEditing || m_pathInput == nullptr || !m_window.isOpen()) {
    return;
  }
  m_window.input().setFocus(m_pathInput->inputArea());
  if (std::exchange(m_pathSelectAll, false)) {
    m_pathInput->selectAll();
  } else {
    m_pathInput->selectRange(m_pathInput->value().size(), m_pathInput->value().size());
  }
  refreshPathMatches();
}

void FilesWindow::closePathField(bool focusList) {
  if (!headerPath()) {
    m_window.dismissSheet();
    return;
  }
  if (!m_pathEditing) {
    return;
  }
  m_pathEditing = false;
  m_pathInput = nullptr;
  m_pathError.clear();
  m_pathSubmit.cancel();
  kLog.debug("path field closed");
  m_window.setTitlePanel(nullptr);
  m_window.refreshTitleSlot();
  if (focusList) {
    m_browser->focusList();
  }
}

void FilesWindow::completePath() {
  const auto matches = pathMatches();
  if (matches.empty()) {
    return;
  }
  std::string common = matches.front();
  for (const std::string& m : matches) {
    std::size_t n = 0;
    while (n < common.size() && n < m.size() && common[n] == m[n]) {
      ++n;
    }
    common.resize(n);
  }
  if (common.size() > m_pathText.size()) {
    m_pathText = common;
    if (m_pathInput != nullptr) {
      m_pathInput->setValue(common);
      m_pathInput->selectRange(common.size(), common.size());
    }
    refreshPathMatches();
  }
}

void FilesWindow::submitPath() {
  fs::path path = fs::path(absolutePathText()).lexically_normal();
  if (!path.has_filename() && path.has_relative_path()) {
    path = path.parent_path(); // "Work/" is the folder Work: a trailing slash would be a part of its own
  }
  struct Found {
    bool folder = false;
    bool parentFolder = false; // asked for a Save picker only
    bool there = false;
  };
  const bool save = m_picker.has_value() && m_picker->request.kind == PickerPortal::Request::Kind::Save;
  // A worker looks: the typed path can be on a mount that does not answer.
  BlockingPool::instance().run<Found>(
      path, m_alive,
      [path, save] {
        std::error_code ec;
        if (fs::is_directory(path, ec)) {
          return Found{.folder = true};
        }
        if (save && fs::is_directory(path.parent_path(), ec)) {
          return Found{.parentFolder = true};
        }
        return Found{.there = fs::exists(path, ec)};
      },
      [this, path, ticket = m_pathSubmit.begin()](const Found& found) {
        if (!m_pathSubmit.current(ticket) || (headerPath() ? !m_pathEditing : m_pathSheet.expired())) {
          return;
        }
        if (found.folder) {
          closePathField(true);
          m_browser->jump(path);
        } else if (found.parentFolder) {
          closePathField(true);
          m_browser->jump(path.parent_path());
          setPickerName(path.filename().string());
        } else if (found.there) {
          closePathField(true);
          m_browser->reveal(path);
        } else {
          m_pathError = i18n::tr("files.toast.no-folder");
          if (m_pathInput != nullptr) {
            m_pathInput->setInvalid(true);
          }
          refreshPathMatches();
        }
      }
  );
}

std::unique_ptr<Node> FilesWindow::buildPathSheet(float s) {
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s, .padding = Tokens::spaceP20 * s,
                         .width = Tokens::componentFilesNameField * s});
  box->addChild(ui::label({.text = i18n::tr("files.goto.title"), .fontSize = Tokens::typeTitle3.size * s,
                           .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1)}));
  box->addChild(ui::input({
      .value = m_pathText,
      .placeholder = std::string("/path/to/folder"),
      .fontSize = Style::fontSizeBody * s,
      .invalid = !m_pathError.empty(),
      .onChange =
          [this](const std::string& text) {
            m_pathText = text;
            m_pathError.clear();
            m_pathSubmit.cancel();
          },
      .onSubmit = [this](const std::string&) { submitPath(); },
      .onKeyEvent =
          [this](std::uint32_t sym, std::uint32_t modifiers) {
            if (sym == XKB_KEY_Tab && (modifiers & (KeyMod::Ctrl | KeyMod::Alt)) == 0) {
              completePath();
              return true;
            }
            return false;
          },
      .configure =
          [this](Input& input) {
            input.inputArea()->setCapturesTab(true);
            input.selectRange(input.value().size(), input.value().size());
            m_window.input().setFocus(input.inputArea());
          },
  }));
  if (!m_pathError.empty()) {
    box->addChild(ui::label({.text = m_pathError, .fontSize = Style::fontSizeCaption * s,
                             .color = colorSpecFromRole(ColorRole::DangerText)}));
  }
  for (const std::string& match : pathMatches()) {
    box->addChild(ui::label({.text = match, .fontSize = Style::fontSizeCaption * s,
                             .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                             .ellipsize = TextEllipsize::Middle}));
  }
  auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * s});
  buttons->addChild(ui::button({.text = std::string(i18n::tr("common.actions.cancel")), .fontSize = Style::fontSizeBody * s,
                                .variant = ButtonVariant::Default, .onClick = [this] { m_window.dismissSheet(); }}));
  buttons->addChild(ui::button({.text = i18n::tr("files.goto.go"), .fontSize = Style::fontSizeBody * s,
                                .variant = ButtonVariant::Primary, .onClick = [this] { submitPath(); }}));
  box->addChild(std::move(buttons));
  return box;
}

void FilesWindow::focusSearch() { m_photosPage != nullptr ? m_photosPage->focusSearch() : m_browser->focusSearch(); }
void FilesWindow::newTab() { m_browser->newTab(); }
bool FilesWindow::closeTab() { return m_browser->closeTab(); }
void FilesWindow::stepTab(int delta) { m_browser->stepTab(delta); }
void FilesWindow::findCommand() {
  m_window.openCommandPalette([this] { m_browser->focusList(); });
}

void FilesWindow::showShortcuts() {
  const auto row = [](const char* group, const char* label, std::vector<std::string> keys) {
    return AppWindow::ShortcutRow{.group = group, .label = i18n::tr(label), .keys = std::move(keys)};
  };
  m_window.openShortcuts({
      row("File", "files.shortcuts.quick-look", {"Space"}),
      row("File", "files.shortcuts.open-in-tab", {"Ctrl", "Enter"}),
      row("View", "files.shortcuts.nth-tab", {"Alt", "1…9"}),
      row("Go", "files.shortcuts.type-path", {"/"}),
  });
}

void FilesWindow::reopenTab() { (void)m_browser->reopenTab(); }
bool FilesWindow::canReopenTab() const { return m_browser->canReopenTab(); }
std::size_t FilesWindow::tabCount() const { return m_browser->tabCount(); }
void FilesWindow::back() { m_browser->back(); }
void FilesWindow::forward() { m_browser->forward(); }
void FilesWindow::up() { m_browser->up(); }
void FilesWindow::selectAll() { inPhotos() ? m_photosPage->selectAll() : m_browser->selectAll(); }
void FilesWindow::invertSelection() { m_browser->invertSelection(); }
void FilesWindow::selectNames(const std::vector<std::string>& names) { m_browser->selectNames(names); }
void FilesWindow::showInGallery(const std::string& name) { m_browser->showInGallery(name); }
void FilesWindow::setView(FileBrowser::View view) { m_browser->setView(view); }
void FilesWindow::toggleHidden() { m_browser->setShowHidden(!m_browser->showHidden()); }

void FilesWindow::groupBy(FileGroupBy group) {
  if (group == FileGroupBy::Tags) {
    m_app.tags().refresh(); // the walk answers through tagsChanged
  }
  m_browser->setGroupBy(group);
}

void FilesWindow::reload() {
  reloadGit();
  if (isPicker()) {
    syncPickerDirectory(true);
  }
  if (inTrash()) {
    loadTrash();
  } else if (inSmartFolder()) {
    goSmart(m_smartShown);
  } else if (inPhotos()) {
    m_photosPage->load();
  } else {
    m_browser->reload();
  }
}

std::vector<fs::path> FilesWindow::selectedPaths() const { return m_browser->selectedPaths(); }

app_launch::NativeOpen FilesWindow::nativePlayerOpen() {
  if (m_photos || m_picker) return {};
  return [this, life = std::weak_ptr(m_alive)](
             GAppInfo* handler, GList* files, const std::string& token, GError** error
         ) -> std::optional<bool> {
    if (life.expired()) return false;
    // Require the handler GIO already chose. A launcher override, a portal
    // path, a flatpak or another application keeps its exact ordinary route.
    if (handler == nullptr || !G_IS_DESKTOP_APP_INFO(handler) || token.empty()
        || app_launch::appIdOf(handler) != document_open_bus::kPlayer
        || !g_desktop_app_info_get_boolean(G_DESKTOP_APP_INFO(handler), "DBusActivatable")) {
      return std::nullopt;
    }
    const char* executable = g_app_info_get_executable(handler);
    if (executable == nullptr || fs::path(executable).filename() != "andromeda-player") return std::nullopt;
    auto* bus = m_app.bus();
    auto* native = WaylandSurface::fromWl(m_window.wlSurface());
    auto* dsk = native != nullptr ? native->dsk() : nullptr;
    auto* display = m_app.loop().wayland().display();
    if (bus == nullptr || dsk == nullptr || display == nullptr || !dsk->supportsDocumentOpen()) return std::nullopt;
    const auto lookup = document_open_bus::findPlayer(*bus);
    if (life.expired()) return false;
    if (lookup.probe == document_open_bus::Probe::AbsentOrLegacy) return std::nullopt;
    if (!lookup.offer) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Player cannot safely open this selection right now");
      return false;
    }
    const auto& offer = *lookup.offer;

    using Status = DskSurfaceClient::DocumentOffer;
    auto verdict = std::make_shared<Status>(Status::Rejected);
    if (!dsk->offerDocumentOpen(token, offer.registration, [verdict](Status status) { *verdict = status; })) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_PENDING, "Another Player open is still being checked");
      return false;
    }
    std::vector<std::string> uris;
    for (auto* link = files; link != nullptr; link = link->next) {
      uris.emplace_back(static_cast<const char*>(link->data));
    }
    if (wl_display_roundtrip(display) >= 0 && !life.expired()) {
      if (*verdict == Status::GuardedFresh && document_open_bus::send(
              *bus, offer, uris, token, [this, life](bool opened) {
                kLog.debug("guarded Player Open terminal result: {}", opened ? "opened" : "refused");
                if (!opened && !life.expired()) {
                  showToast(i18n::tr("files.window.cant-open", "name", "Player"), false);
                }
              }
          )) return true; // The chosen handler accepted dispatch, not necessarily playback.
    }

    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Player could not confirm this workspace");
    return false; // A guarded failure cannot become a second, ordinary Open.
  };
}

void FilesWindow::openSelection() {
  if (inTrash()) {
    return;
  }
  // One item opens as a click would: folders, archives, rows of an archive listing, the picker.
  if (m_browser->activateSelection()) {
    return;
  }
  const auto paths = selectedPaths();
  if (m_picker.has_value()) {
    if (m_picker->request.kind == PickerPortal::Request::Kind::Open) {
      pickerAccept();
    }
    return;
  }
  std::vector<std::string> uris;
  uris.reserve(paths.size());
  for (const auto& path : paths) {
    uris.push_back(uriFor(path));
  }
  app_launch::openUris(uris, tokenFor(m_app.loop().wayland(), m_window.wlSurface()),
                       [this, &paths, alive = std::weak_ptr(m_alive)](std::size_t first, const GError* error) {
                         if (alive.expired()) return;
                         const auto& path = paths[first];
                         showToast(i18n::tr("files.window.cant-open", "name", path.filename().string()), false);
                         kLog.warn("open {}: {}", path.string(), error != nullptr ? error->message : "?");
                       }, nativePlayerOpen());
}

bool FilesWindow::canOpenWith() const {
  if (inTrash() || m_picker.has_value() || !hasSelection()) {
    return false;
  }
  return std::ranges::none_of(m_browser->selectedRows(), [](const auto& row) { return row->isDir; });
}

void FilesWindow::openWith() {
  if (!canOpenWith()) {
    return;
  }
  presentOpenWith(selectedPaths(), false);
}

void FilesWindow::presentOpenWith(std::vector<fs::path> paths, bool alwaysUse) {
  if (paths.empty()) {
    return;
  }
  const auto info = statFile(paths.front());
  AppChooserPortal::ChooseRequest request{.appId = {}, .parentWindow = {}, .choices = {}, .lastChoice = {},
                                          .contentType = info ? info->contentType.str() : std::string(),
                                          .filename = paths.size() == 1 ? paths.front().filename().string() : ""};
  // The answer runs inside the sheet: the sheet goes after this callback.
  m_openWith = std::make_shared<AppChooserSheet>(
      std::move(request),
      [this, paths, alive = std::weak_ptr<bool>(m_alive)](std::uint32_t response, const std::string& id) {
        m_window.dismissSheet();
        if (response == 0) {
          launchWith(id, paths);
        }
        DeferredCall::callLater([this, alive] {
          if (!alive.expired()) {
            m_openWith.reset();
          }
        });
      },
      [this] { m_window.requestRebuild(); },
      [this](Input& input) { m_window.input().setFocus(input.inputArea()); });
  m_openWith->setFile(paths, &m_app.thumbnails());
  m_openWith->setAlwaysUse(alwaysUse);
  m_window.presentSheet([sheet = m_openWith](float scale) { return sheet->build(scale); },
                        [sheet = std::weak_ptr<AppChooserSheet>(m_openWith)] {
                          if (const auto live = sheet.lock()) {
                            live->cancel();
                          }
                        });
}

void FilesWindow::launchWith(const std::string& id, const std::vector<fs::path>& paths) {
  GDesktopAppInfo* app = g_desktop_app_info_new((id + ".desktop").c_str());
  if (app == nullptr) {
    showToast(i18n::tr("files.toast.cant-find-app"), false);
    return;
  }
  GList* uris = nullptr;
  for (const fs::path& path : paths) {
    uris = g_list_append(uris, g_strdup(uriFor(path).c_str()));
  }
  GError* error = nullptr;
  if (!app_launch::launchUris(G_APP_INFO(app), uris, tokenFor(m_app.loop().wayland(), m_window.wlSurface()), &error)) {
    showToast(i18n::tr("files.toast.cant-open-with", "app", g_app_info_get_name(G_APP_INFO(app))), false);
    kLog.warn("open with {}: {}", id, error != nullptr ? error->message : "?");
    g_clear_error(&error);
  } else {
    kLog.info("opened {} items with {}", paths.size(), id);
  }
  g_list_free_full(uris, g_free);
  g_object_unref(app);
}

void FilesWindow::copySelection(bool cut) {
  if (inTrash() || !hasSelection()) {
    return;
  }
  const auto paths = selectedPaths();
  m_app.clipboard() = {.paths = paths, .cut = cut};
  refreshCommandBar();
  // The system clipboard too, so other apps paste the files (GNOME, KDE and browsers read one of these types).
  std::string uris;
  std::string text;
  for (const fs::path& p : paths) {
    uris += uriFor(p) + "\r\n";
    text += (text.empty() ? "" : "\n") + p.string();
  }
  std::string gnome = cut ? "cut" : "copy";
  for (const fs::path& p : paths) {
    gnome += "\n" + uriFor(p);
  }
  if (DragAndDrop* dnd = m_app.loop().wayland().dragAndDrop()) {
    dnd->setSelection(m_app.loop().wayland().lastInputSerial(),
                      {.mimeTypes = {"x-special/gnome-copied-files", uri::kUriListMime, "application/x-kde-cutselection",
                                     "text/plain;charset=utf-8", "text/plain"},
                       .data = [uris, text, gnome, cut](const std::string& mime) -> std::string {
                         if (mime == "x-special/gnome-copied-files") {
                           return gnome;
                         }
                         if (mime == uri::kUriListMime) {
                           return uris;
                         }
                         if (mime == "application/x-kde-cutselection") {
                           return cut ? "1" : "0";
                         }
                         return text;
                       }});
  }
  showToast(i18n::tr(cut ? "files.toast.cut" : "files.toast.copied", "items", noun(paths.size())), false);
}

void FilesWindow::copyLocation() {
  const auto paths = selectedPaths();
  copyPaths(paths.empty() ? std::vector<fs::path>{location()} : paths);
}

void FilesWindow::copyPaths(const std::vector<fs::path>& paths) {
  std::string text;
  for (const fs::path& p : paths) {
    text += (text.empty() ? "" : "\n") + p.string();
  }
  if (DragAndDrop* dnd = m_app.loop().wayland().dragAndDrop()) {
    dnd->setSelection(m_app.loop().wayland().lastInputSerial(),
                      {.mimeTypes = {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING"},
                       .data = [text](const std::string&) { return text; }});
    kLog.debug("location copied {}", Private{text});
    showToast(i18n::tr("files.toast.copied-location"), false);
  }
}

void FilesWindow::startJob(const char* verb, std::size_t count, std::function<void(FileOpsClient&, FileOpsClient::Started)> start,
                           std::function<void(const std::string& job)> started, std::function<void()> refused,
                           std::function<void(const FileOpsClient::Job*)> settled) {
  FileOpsClient* ops = m_app.fileOps();
  if (ops == nullptr) {
    showToast(i18n::tr("files.toast.no-file-ops"), false);
    if (refused) refused();
    if (settled) settled(nullptr);
    return;
  }
  showToast(i18n::tr((std::string("files.job.progress-") + verb).c_str(), "items", noun(count)), false);
  reportStartFailures(*ops, [&] {
    start(*ops, [this, app = &m_app, ops, alive = std::weak_ptr<bool>(m_alive), started = std::move(started),
                 refused = std::move(refused), settled = std::move(settled)](
                    const std::string& job, const std::string&) {
      if (job.empty()) {
        if (!alive.expired() && refused) refused();
        if (settled) settled(nullptr);
        return;
      }
      const auto observe = [&] {
        ops->waitForFinished(job, [settled](const FileOpsClient::Job& finished) {
          settled(&finished);
        });
      };
      if (alive.expired()) {
        if (!settled) {
          (void)app->adoptLateDropJob(job);
          return;
        }
        handoffLateDrop(observe, [&] {
          const auto* current = ops->job(job);
          return current != nullptr && current->finished();
        }, [&] { return app->adoptLateDropJob(job); }, [&] { ops->cancel(job); });
        return;
      }
      m_jobs.insert(job);
      if (started) started(job);
      if (settled) {
        // Replay a conflict if the daemon published it before Start replied.
        adoptJobs({job});
        observe();
      }
    });
  });
}

void FilesWindow::reportStartFailures(FileOpsClient& ops, const std::function<void()>& issue) {
  ops.reportStartFailures(
      [this, alive = std::weak_ptr<bool>(m_alive)](const std::string& reason, std::function<void()> retry) {
        if (!alive.expired()) {
          showOperationError(reason, std::move(retry));
        }
      },
      issue);
}

void FilesWindow::paste() {
  if (!canAddHere()) {
    return;
  }
  // The clipboard's owner may answer late, when the window shows another folder.
  const AdminView* admin = adminHere();
  const fs::path into = admin != nullptr ? admin->dir() : location();
  // Files another app copied come from the system clipboard; our own copy stays in m_app.clipboard().
  DragAndDrop* dnd = m_app.loop().wayland().dragAndDrop();
  if (dnd != nullptr && !dnd->ownsSelection() && !dnd->selectionTypes().empty()) {
    const auto offered = dnd->selectionTypes();
    const bool files = std::ranges::contains(offered, "x-special/gnome-copied-files") || std::ranges::contains(offered, uri::kUriListMime);
    if (!files && inFolder()) { // a copied picture, such as a screenshot
      std::vector<std::string> pictures;
      for (const auto& [mime, ext] : kPictures) {
        pictures.emplace_back(mime);
      }
      if (std::ranges::any_of(pictures, [&](const std::string& mime) { return std::ranges::contains(offered, mime); })) {
        dnd->readSelection(pictures, [this, folder = location(), alive = std::weak_ptr<bool>(m_alive)](const std::string& mime, std::string bytes) {
          if (!alive.expired() && !bytes.empty()) {
            saveData(folder, mime, bytes, true, {});
          }
        });
        return;
      }
    }
    dnd->readSelection({"x-special/gnome-copied-files", uri::kUriListMime},
                       [this, into, asAdmin = admin != nullptr,
                        alive = std::weak_ptr<bool>(m_alive)](const std::string& mime, std::string bytes) {
                         if (alive.expired() || mime.empty()) {
                           return;
                         }
                         bool cut = false;
                         std::vector<fs::path> paths;
                         std::istringstream lines(bytes);
                         std::string line;
                         for (bool first = true; std::getline(lines, line); first = false) {
                           if (!line.empty() && line.back() == '\r') {
                             line.pop_back();
                           }
                           if (first && mime == "x-special/gnome-copied-files") {
                             cut = line == "cut";
                             continue;
                           }
                           if (line.empty() || line.front() == '#') {
                             continue;
                           }
                           if (auto path = uri::pathFromFileUri(line)) {
                             paths.emplace_back(*path);
                           }
                         }
                         kLog.debug("paste {} items from the clipboard ({})", paths.size(), cut ? "cut" : "copy");
                         if (paths.empty()) {
                           return;
                         }
                         m_app.clipboard() = {.paths = std::move(paths), .cut = cut};
                         pasteInternal(into, asAdmin);
                       });
    return;
  }
  pasteInternal(into, admin != nullptr);
}

void FilesWindow::pasteInternal(const fs::path& folder, bool admin) {
  auto clip = m_app.clipboard();
  if (clip.paths.empty()) {
    return;
  }
  if (admin) {
    if (AdminView* view = adminHere()) {
      if (clip.cut) {
        m_app.clipboard() = {};
        refreshCommandBar();
      }
      view->transfer(clip.paths, folder, clip.cut);
    }
    return;
  }
  if (clip.cut) {
    m_app.clipboard() = {};
    refreshCommandBar();
    startJob("move", clip.paths.size(), [&](FileOpsClient& ops, auto done) { ops.move(clip.paths, folder, done); });
  } else {
    startJob("copy", clip.paths.size(), [&](FileOpsClient& ops, auto done) { ops.copy(clip.paths, folder, done); });
  }
}

void FilesWindow::trashSelection() {
  if (adminHere() != nullptr) {
    askDeleteSelection(); // root's Trash is no place for system files: delete, after a confirm
    return;
  }
  const auto paths = selectedPaths();
  if (inTrash() || paths.empty()) {
    return;
  }
  const auto trash = [this, paths] {
    startJob("trash", paths.size(), [&](FileOpsClient& ops, auto done) { ops.trash(paths, done); });
  };
  if (!m_app.settings().askTrash) {
    trash();
    return;
  }
  kLog.debug("ask trash {} items", paths.size());
  confirmRemoval(paths.size() == 1 ? i18n::tr("files.trash.confirm-one", "name", paths.front().filename().string())
                                   : i18n::trp("files.trash.confirm-many", static_cast<long>(paths.size())),
                 i18n::tr("files.trash.confirm-body"), i18n::tr("files.commands.edit-trash"), trash);
}

void FilesWindow::restoreSelection() {
  if (!inTrash() || !hasSelection()) {
    return;
  }
  std::set<std::string> selected;
  for (const auto& row : m_browser->selectedRows()) {
    selected.insert(row->name);
  }
  std::vector<std::pair<fs::path, std::string>> items;
  for (const TrashItem& item : m_trash) {
    if (selected.contains((item.trashDir / "files" / item.name).string())) {
      items.emplace_back(item.trashDir, item.name);
    }
  }
  startJob("restore", items.size(), [&](FileOpsClient& ops, auto done) { ops.restore(items, done); });
}

void FilesWindow::undo() { pasteIsLast() ? undoPaste() : runHistory(JobHistory::Step::Undo); }
void FilesWindow::redo() { runHistory(JobHistory::Step::Redo); }

void FilesWindow::runHistory(JobHistory::Step step) {
  FileOpsClient* ops = m_app.fileOps();
  const auto taken = ops != nullptr ? m_app.history().take(step) : std::nullopt;
  if (!taken.has_value()) {
    return;
  }
  const std::string& job = taken->job;
  kLog.debug("{} {}", step == JobHistory::Step::Undo ? "undo" : "redo", job);
  // Redo is the undo of an undo job: the daemon keeps each undo's own inverse.
  startJob(step == JobHistory::Step::Undo ? "undo" : "redo", 1,
           [&](FileOpsClient& c, auto done) {
             c.undo(job, [app = &m_app, ops, taken = *taken, done](const std::string& undoJob, const std::string& error) {
               if (undoJob.empty()) {
                 app->history().refused(taken, ops->job(taken.job));
               } else {
                 app->history().accepted(taken, undoJob);
               }
               done(undoJob, error);
             });
           },
           [this, tagJob = m_app.tags().ownsJob(job)](const std::string& undoJob) {
             if (tagJob) {
               m_renameDone[undoJob] = [this](const std::string&) { m_app.tags().refresh(true); };
             }
           },
           [this] { refreshCommandBar(); });
}

// An admin tab hides Undo: its changes have no undo, and undoing another tab's change from here confuses.
bool FilesWindow::canUndo() const noexcept {
  return adminHere() == nullptr && (pasteIsLast() || !m_app.history().jobs(JobHistory::Step::Undo).empty());
}
bool FilesWindow::canRedo() const noexcept { return adminHere() == nullptr && !m_app.history().jobs(JobHistory::Step::Redo).empty(); }

void FilesWindow::showConflict(const FileOpsClient::Job& job) {
  const auto& [source, target] = *job.conflict;
  kLog.debug("conflict sheet {}", job.folderClash.has_value() ? "merge" : "file");
  const bool shown = m_conflict != nullptr; // the next question of the same job: no Skip for the shown sheet
  m_conflict = std::make_shared<ConflictSheet>(
      ConflictSheet::Info{.verb = i18n::tr(job.kind == "move" ? "files.conflict.verb-moving" : "files.conflict.verb-copying"), .source = source, .target = target,
                          .totalFiles = job.totalFiles, .conflictIndex = job.conflictIndex,
                          .conflictTotal = job.conflictTotal, .folderClash = job.folderClash},
      &m_app.thumbnails(),
      [this, alive = std::weak_ptr<bool>(m_alive)](ConflictSheet::Choice choice, bool applyToAll) {
        if (alive.expired()) {
          return;
        }
        m_applyToAll = applyToAll;
        switch (choice) {
        case ConflictSheet::Choice::Replace:
          resolveConflict(FileOpsClient::Resolution::Replace);
          break;
        case ConflictSheet::Choice::Skip:
          resolveConflict(FileOpsClient::Resolution::Skip);
          break;
        case ConflictSheet::Choice::KeepBoth:
          resolveConflict(FileOpsClient::Resolution::KeepBoth);
          break;
        case ConflictSheet::Choice::Merge:
          resolveConflict(FileOpsClient::Resolution::Merge);
          break;
        case ConflictSheet::Choice::Stop:
          if (m_conflictJob.has_value() && m_app.fileOps() != nullptr) {
            m_app.fileOps()->cancel(*m_conflictJob);
          }
          closeConflict();
          break;
        }
      },
      [this] { m_window.requestRebuild(); });
  kLog.debug("job conflict sheet {}", Private{target.filename().string()});
  auto build = [sheet = m_conflict](float scale) { return sheet->build(scale); };
  auto skip = [sheet = std::weak_ptr<ConflictSheet>(m_conflict)] {
    if (const auto live = sheet.lock()) {
      live->choose(ConflictSheet::Choice::Skip);
    }
  };
  if (shown) {
    m_window.replaceSheet(std::move(build), std::move(skip));
  } else {
    m_window.presentSheet(std::move(build), std::move(skip));
  }
}

void FilesWindow::askConflict(const FileOpsClient::Job& job) {
  // One sheet at a time: another job's question waits until this one closes. A question already closed here
  // (answered or stopped) does not open again while the job still reads "conflict".
  if (const auto closed = m_conflictClosed.find(job.path);
      (m_conflictJob.has_value() && m_conflictJob != job.path) ||
      (closed != m_conflictClosed.end() && job.conflictIndex <= closed->second)) {
    return;
  }
  // The same job's next question (k moved on) gets a fresh sheet too.
  // FolderClash can arrive in a later PropertiesChanged than the conflict: the Merge sheet then replaces the file one.
  if (m_conflictJob != job.path || m_conflict == nullptr || job.conflictIndex != m_conflictShownIndex ||
      (job.folderClash.has_value() && !m_conflict->isMerge())) {
    m_conflictJob = job.path;
    m_conflictShownIndex = job.conflictIndex;
    showConflict(job);
  }
}

void FilesWindow::closeConflict() {
  if (m_conflictJob.has_value()) {
    m_conflictClosed[*m_conflictJob] = m_conflictShownIndex;
  }
  m_conflictJob.reset();
  m_applyToAll = false;
  if (m_conflict != nullptr) {
    m_window.dismissSheet();
    // The sheet's own button runs this: the sheet lives until after the callback. m_conflict is empty at once, so
    // the next question presents a sheet instead of replacing the dismissed one.
    DeferredCall::callLater([sheet = std::move(m_conflict)] {});
  }
  // A question of another job of this window waited for the sheet. It is asked on the next turn: this runs from the
  // sheet's cancel when another sheet replaces it, and a sheet presented inside that replacement would be lost.
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    const FileOpsClient* ops = m_app.fileOps();
    for (const std::string& path : m_jobs) {
      if (const FileOpsClient::Job* job = ops != nullptr ? ops->job(path) : nullptr) {
        if (job->state == "conflict" && job->conflict.has_value()) {
          askConflict(*job);
          if (m_conflictJob.has_value()) {
            return;
          }
        }
      }
    }
  });
}

void FilesWindow::resolveConflict(FileOpsClient::Resolution resolution) {
  if (!m_conflictJob.has_value() || m_app.fileOps() == nullptr) {
    return;
  }
  kLog.debug("conflict resolve {} {}", static_cast<int>(resolution), *m_conflictJob);
  m_app.fileOps()->resolveConflict(*m_conflictJob, resolution, m_applyToAll);
  closeConflict();
  rebuild();
}

std::vector<FileOpsClient::Job> FilesWindow::pillJobs() const {
  std::vector<FileOpsClient::Job> out;
  const FileOpsClient* ops = m_app.fileOps();
  const auto now = std::chrono::steady_clock::now();
  for (const std::string& path : m_jobs) {
    const FileOpsClient::Job* job = ops != nullptr ? ops->job(path) : nullptr;
    const auto started = m_jobStarted.find(path);
    if (job != nullptr && !job->finished() && started != m_jobStarted.end() && now - started->second >= kPillDelay) {
      out.push_back(*job);
    }
  }
  for (const auto& [path, job] : m_phoneJobs) {
    out.push_back(job);
  }
  return out;
}

void FilesWindow::armPillTimer() {
  // The earliest job still waiting for its kPillDelay decides when the pill looks again.
  const auto now = std::chrono::steady_clock::now();
  std::optional<std::chrono::steady_clock::duration> next;
  for (const auto& [path, started] : m_jobStarted) {
    if (const auto left = started + kPillDelay - now; left > std::chrono::steady_clock::duration::zero()) {
      next = next.has_value() ? std::min(*next, left) : left;
    }
  }
  if (next.has_value()) {
    m_pillTimer.start(std::chrono::duration_cast<std::chrono::milliseconds>(*next) + std::chrono::milliseconds(1), [this] {
      updateJobPill();
      armPillTimer();
    });
  }
}

double FilesWindow::jobRate(const std::string& path) const {
  const auto it = m_rateSamples.find(path);
  if (it == m_rateSamples.end() || it->second.size() < 2) {
    return 0.0;
  }
  const auto& [t0, b0] = it->second.front();
  const auto& [t1, b1] = it->second.back();
  const double seconds = std::chrono::duration<double>(t1 - t0).count();
  return seconds > 0.0 && b1 >= b0 ? static_cast<double>(b1 - b0) / seconds : 0.0;
}

void FilesWindow::sampleRate(const FileOpsClient::Job& job) {
  auto& samples = m_rateSamples[job.path];
  if (job.state != "running") {
    samples.clear(); // paused or asking: the time does not count
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  samples.emplace_back(now, job.doneBytes);
  while (samples.size() > 2 && now - samples.front().first > kRateWindow) {
    samples.pop_front();
  }
}

void FilesWindow::updateJobPill() {
  const auto jobs = pillJobs();
  if (jobs.size() != m_pillShown) {
    m_pillShown = jobs.size();
    kLog.debug("job pill {}", jobs.size());
    // A new or finished job: the open popover takes its new height on the rebuilt pill, in place (layout callback);
    // with no job left it closes.
    if (jobs.empty()) {
      m_window.closePopover();
    }
    m_resizeJobs = m_window.popoverOpen();
    m_window.requestRebuild();
    return;
  }
  if (m_pillRing != nullptr) {
    m_pillRing->setProgress(job_pill::combined(jobs));
    m_window.invalidate();
  }
  if (!m_window.popoverOpen()) {
    return;
  }
  // A rebuild between press and release drops the click: rebuild only when the rows' circles change.
  if (job_pill::layoutKey(jobs) != m_popoverKey) {
    m_window.refreshPopover();
  } else {
    job_pill::update(m_popoverRows, jobs, [this](const std::string& path) { return jobRate(path); });
    m_window.invalidatePopover();
  }
}

void FilesWindow::stepIconSize(int steps) {
  m_browser->setIconSize(steps == 0 ? 0.0F : m_browser->iconSize() + static_cast<float>(steps) * Tokens::spaceP16);
}

void FilesWindow::openViewOptions(const Node* anchor) {
  if (m_picker.has_value()) {
    return;
  }
  // FILES-UI-SPEC §16: 340 wide (five sort segments + the direction circle), padding 16, gap 12; captions 500 12
  // label_2 over their controls. The height is the sum of the rows; the icon size row shows in the icons view only.
  constexpr float kWidth = 340.0F;
  constexpr float kBaseHeight = 400.0F;
  constexpr float kIconRow = 60.0F;
  const float kColumnsRows = 32.0F + (3.0F * Tokens::sizeRow); // the list view's Columns caption and three toggles
  const FileBrowser::View view = m_browser->view();
  const float kHeight = kBaseHeight + (view == FileBrowser::View::Icons ? kIconRow : 0.0F)
                      + (view == FileBrowser::View::List ? kColumnsRows : 0.0F);
  const Node* at = anchor != nullptr ? anchor : m_browser->viewOptionsAnchor();
  if (at == nullptr) {
    return;
  }
  kLog.debug("view options");
  m_window.openPopover(at, kWidth, kHeight, [this](float s) {
    FileBrowser& b = *m_browser;
    const FileBrowserViewState v = b.viewState();
    auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s, .padding = Tokens::spaceP16 * s});
    auto head = ui::column({.align = FlexAlign::Start});
    head->addChild(ui::label({.text = b.title(), .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::SemiBold,
                              .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                              .ellipsize = TextEllipsize::Middle}));
    const bool own = b.listingId().empty() && !location().empty();
    head->addChild(ui::label({.text = i18n::tr(own ? "files.viewopts.saved" : "files.viewopts.temporary"),
                              .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::Medium,
                              .color = colorSpecFromRole(ColorRole::Label2)}));
    box->addChild(std::move(head));
    const auto caption = [&](const std::string& text) {
      return ui::label({.text = std::string(text), .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::Medium,
                        .color = colorSpecFromRole(ColorRole::Label2)});
    };
    const auto group = [&](const std::string& text, std::unique_ptr<Node> control) {
      auto g = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
      g->addChild(caption(text));
      g->addChild(std::move(control));
      box->addChild(std::move(g));
    };
    group(i18n::tr("desk.menu.view"), ui::segmented({.options = std::vector<ui::SegmentedOption>{{.glyph = "layout-grid", .tooltip = i18n::tr("files.view.icons")},
                                                                             {.glyph = "list", .tooltip = i18n::tr("files.view.list")},
                                                                             {.glyph = "columns-3", .tooltip = i18n::tr("files.view.columns")},
                                                                             {.glyph = "photo", .tooltip = i18n::tr("files.view.gallery")}},
                                 .selectedIndex = v.view, .scale = s, .equalSegmentWidths = true,
                                 .height = Tokens::sizeControlM * s,
                                 .onChange = [this](std::size_t i) {
                                   m_browser->setView(static_cast<FileBrowser::View>(i));
                                   openViewOptions(); // the icon size row comes or goes: the popover resizes
                                 }}));
    if (static_cast<FileBrowser::View>(v.view) == FileBrowser::View::Icons) {
      group(i18n::tr("files.viewopts.icon-size"), ui::slider({.minValue = Tokens::componentFilesIconMin, .maxValue = Tokens::componentFilesIconMax,
                                     .step = Tokens::spaceP16, .value = b.iconSize(),
                                     .controlHeight = Tokens::sizeControlS * s,
                                     .onValueChanged = [this](double value) { m_browser->setIconSize(static_cast<float>(value)); }}));
    }
    static constexpr std::array<std::pair<const char*, FileSortKey>, 5> kKeys{{{"files.viewopts.sort-name", FileSortKey::Name},
                                                                               {"files.viewopts.sort-modified", FileSortKey::Modified},
                                                                               {"files.viewopts.sort-added", FileSortKey::Added},
                                                                               {"files.viewopts.sort-size", FileSortKey::Size},
                                                                               {"files.viewopts.sort-kind", FileSortKey::Kind}}};
    std::vector<ui::SegmentedOption> sorts;
    std::size_t current = 0;
    for (std::size_t i = 0; i < kKeys.size(); ++i) {
      sorts.push_back({.label = i18n::tr(kKeys[i].first)});
      current = kKeys[i].second == v.sort.key ? i : current;
    }
    auto sortRow = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    sortRow->addChild(ui::segmented({.options = std::move(sorts), .selectedIndex = current, .text = Segmented::Text::Footnote,
                                     .scale = s, .compact = true, .height = Tokens::sizeControlM * s, .flexGrow = 1.0F,
                                     .onChange = [this](std::size_t i) {
                                       FileSort sort = m_browser->sortOrder();
                                       if (sort.key != kKeys[i].second) {
                                         m_browser->setSort(kKeys[i].second);
                                       }
                                       m_window.refreshPopover();
                                     }}));
    Button::ButtonPalette plain = Button::defaultPalette(ButtonVariant::Default);
    plain.borderWidth = 0.0F;
    const float circle = Tokens::sizeControlM * s;
    sortRow->addChild(ui::button({.glyph = std::string(v.sort.descending ? "sort-descending" : "sort-ascending"),
                                  .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Default,
                                  .customPalette = plain, .tooltip = i18n::tr(v.sort.descending ? "files.viewopts.descending" : "files.viewopts.ascending"),
                                  .radius = circle / 2.0F, .width = circle, .height = circle, .onClick = [this] {
                                    FileSort sort = m_browser->sortOrder();
                                    sort.descending = !sort.descending;
                                    m_browser->setSortOrder(sort);
                                    m_window.refreshPopover();
                                  }}));
    group(i18n::tr("files.viewopts.sort-by"), std::move(sortRow));
    static constexpr std::array<std::pair<const char*, FileGroupBy>, 5> kGroups{{{"files.viewopts.group-none", FileGroupBy::None},
                                                                                 {"files.viewopts.group-kind", FileGroupBy::Kind},
                                                                                 {"files.viewopts.group-date", FileGroupBy::Date},
                                                                                 {"files.viewopts.group-size", FileGroupBy::Size},
                                                                                 {"files.viewopts.group-tags", FileGroupBy::Tags}}};
    std::vector<ui::SegmentedOption> groups;
    std::size_t groupNow = 0;
    for (std::size_t i = 0; i < kGroups.size(); ++i) {
      groups.push_back({.label = i18n::tr(kGroups[i].first)});
      groupNow = kGroups[i].second == v.group ? i : groupNow;
    }
    group(i18n::tr("files.viewopts.group-by"), ui::segmented({.options = std::move(groups), .selectedIndex = groupNow,
                                     .text = Segmented::Text::Footnote, .scale = s, .compact = true,
                                     .equalSegmentWidths = true, .height = Tokens::sizeControlM * s,
                                     .onChange = [this](std::size_t i) { groupBy(kGroups[i].second); }}));
    const auto toggleRow = [&](const std::string& text, bool on, std::function<void(bool)> change) {
      auto row = ui::row({.align = FlexAlign::Center, .height = Tokens::sizeRow * s});
      row->addChild(ui::label({.text = std::string(text), .fontSize = Style::fontSizeBody * s,
                               .color = colorSpecFromRole(ColorRole::Label1), .flexGrow = 1.0F}));
      row->addChild(ui::toggle({.checked = on, .scale = s, .onChange = std::move(change)}));
      return row;
    };
    if (static_cast<FileBrowser::View>(v.view) == FileBrowser::View::List) {
      static constexpr std::array<std::pair<const char*, std::uint8_t>, 3> kColumns{
          {{"files.viewopts.dimensions", file_columns::kDimensions}, {"files.viewopts.duration", file_columns::kDuration}, {"files.viewopts.artist", file_columns::kArtist}}};
      auto columns = ui::column({.align = FlexAlign::Stretch});
      for (const auto& [label, bit] : kColumns) {
        columns->addChild(toggleRow(i18n::tr(label), (b.listColumns() & bit) != 0, [this, bit](bool) {
          m_browser->setListColumns(static_cast<std::uint8_t>(m_browser->listColumns() ^ bit));
        }));
      }
      group(i18n::tr("files.viewopts.columns"), std::move(columns));
    }
    auto shows = ui::column({.align = FlexAlign::Stretch});
    shows->addChild(toggleRow(i18n::tr("files.commands.view-hidden"), v.showHidden, [this](bool on) { m_browser->setShowHidden(on); }));
    shows->addChild(toggleRow(i18n::tr("files.commands.view-extensions"), v.extensions, [this](bool on) { m_browser->setShowExtensions(on); }));
    box->addChild(std::move(shows));
    box->addChild(ui::button({.text = i18n::tr("files.viewopts.defaults"), .fontSize = Style::fontSizeBody * s,
                              .variant = ButtonVariant::Default, .customPalette = plain, .paddingH = Tokens::spaceP12 * s,
                              .radius = Style::scaledRadius(Tokens::radiusR8, s), .height = Tokens::sizeControlM * s, .onClick = [this] {
                                view_store::writeDefault(view_store::encode(m_browser->viewState()));
                                kLog.debug("view default {}", view_store::encode(m_browser->viewState()));
                                m_window.closePopover();
                              }}));
    return box;
  });
}

void FilesWindow::openJobsPopover() {
  const auto jobs = pillJobs();
  if (m_pillAnchor == nullptr || jobs.empty()) {
    return;
  }
  kLog.debug("job popover open");
  m_window.openPopover(m_pillAnchor, job_pill::kPopoverWidth, job_pill::popoverHeight(jobs.size()), [this](float s) {
    const auto now = pillJobs();
    m_popoverKey = job_pill::layoutKey(now);
    return job_pill::popover(
        now, s, [this](const std::string& path) { return jobRate(path); },
        [this](const std::string& path) {
          kLog.debug("job cancel {}", path);
          if (path.starts_with("link:")) {
            if (LinkShare* link = m_app.linkShare()) {
              link->cancel(path.substr(5));
            }
          } else if (FileOpsClient* ops = m_app.fileOps()) {
            ops->cancel(path);
          }
        },
        [this](const std::string& path, bool pause) {
          kLog.debug("job {} {}", pause ? "pause" : "resume", path);
          if (FileOpsClient* ops = m_app.fileOps()) {
            pause ? ops->pause(path) : ops->resume(path);
          }
        },
        &m_popoverRows);
  });
}

void FilesWindow::refreshSearches() {
  for (FileBrowser* pane : browsers()) {
    pane->refreshSearch();
  }
}

void FilesWindow::onJobChanged(const FileOpsClient::Job& job) {
  if (m_jobs.contains(job.path)) {
    kLog.debug("job {} {} {}", job.kind, job.state, job.path);
    if (m_jobStarted.emplace(job.path, std::chrono::steady_clock::now()).second) {
      // Short jobs (rename, new folder) finish before the pill would show.
      armPillTimer();
    }
    sampleRate(job);
    if (job.finished()) {
      m_jobStarted.erase(job.path);
      m_rateSamples.erase(job.path);
    }
    updateJobPill();
  }
  if (job.finished()) {
    // The first answer drops files that are gone; the second has the new names, once the index has read them.
    refreshSearches();
    m_searchTimer.start(kIndexCatchUp, [this] { refreshSearches(); });
    if (inPhotos()) {
      m_photosPage->load(); // a photo deleted, put back or renamed
    }
  }
  // A finished operation can change the Trash and Storage in every window, not just where it started.
  const bool touchesStorage = job.kind == "trash" || job.kind == "trash_old_downloads" || job.kind == "restore" ||
                              job.kind == "undo" || job.kind == "delete" || job.kind == "storage_cleanup";
  if (touchesStorage && job.finished() && m_trashReloaded.insert(job.path).second) {
    forgetTrashDirs();
    loadTrash();
    if (m_storagePage != nullptr) {
      m_storagePage->refreshAfterFileChange();
    }
  }
  if (!m_jobs.contains(job.path)) {
    return;
  }
  if (job.state == "conflict" && job.conflict.has_value()) {
    askConflict(job);
    return;
  }
  if (m_conflictJob == job.path && job.state != "conflict") {
    closeConflict(); // answered from another app, or the job ended
  }
  if (!job.finished()) {
    return; // the job pill shows the progress
  }
  m_jobs.erase(job.path);
  m_conflictClosed.erase(job.path);
  const bool undoable = m_app.history().ended(job);
  if (auto it = m_renameDone.find(job.path); it != m_renameDone.end()) {
    auto done = std::move(it->second);
    m_renameDone.erase(it);
    done(job.state == "done" ? std::string() : job.error.empty() ? i18n::tr("files.window.name-not-changed") : job.error);
  }
  kLog.debug("job {} {}{}", job.kind, job.state, job.undoable ? " undoable" : "");
  refreshCommandBar();
  if (job.state == "done") {
    showToast(jobResultText(job), undoable);
  } else if (job.state == "failed" && job.kind == "extract" && m_extracts.contains(job.path) &&
             (job.error.ends_with("password needed") || job.error.ends_with("wrong password"))) {
    openExtractSheet(m_extracts.at(job.path).archive, job.error.ends_with("wrong password")
                                                           ? ExtractSheet::State::WrongPassword
                                                           : ExtractSheet::State::PasswordNeeded);
  } else if (job.state == "failed") {
    showToast(jobResultText(job), undoable);
  }
  // A finished, failed or cancelled extract leaves the map; only a done one runs its follow-up.
  if (const auto extract = m_extracts.find(job.path);
      job.kind == "extract" && extract != m_extracts.end() && job.state != "running" && job.state != "conflict") {
    const PendingExtract done = extract->second;
    m_extracts.erase(extract);
    if (job.state == "done" && done.request.trashArchive && m_app.fileOps() != nullptr) {
      m_app.fileOps()->trash({done.archive});
    }
    if (job.state == "done" && done.request.showWhenDone) {
      m_browser->jump(done.request.destination);
    }
  }
}

void FilesWindow::onJobRemoved(const std::string& job) {
  m_trashReloaded.erase(job);
  refreshCommandBar();
}

void FilesWindow::showOperationError(const std::string& reason, std::function<void()> retry) {
  showToast(i18n::tr("files.job.start-failed", "error", reason), false, std::move(retry));
}

void FilesWindow::showToast(std::string text, bool undo, std::function<void()> retry, std::string actionLabel) {
  if (undo) {
    showActionToast(std::move(text), i18n::tr("files.window.undo"), [this] { this->undo(); });
  } else {
    showActionToast(
        std::move(text), actionLabel.empty() ? i18n::tr("files.getinfo.retry") : std::move(actionLabel), std::move(retry)
    );
  }
}

void FilesWindow::placeToast() {
  m_toast.setBottom(m_photosPage != nullptr ? std::max(m_photosPage->bottomRoom(), m_browser->galleryBottom()) : m_browser->galleryBottom());
}

void FilesWindow::showActionToast(std::string text, std::string label, std::function<void()> action) {
  placeToast();
  m_toast.show(std::move(text), std::move(label), std::move(action));
  startToastTimer();
  syncToast();
}

// A running job takes the notice back once the one over it is gone.
void FilesWindow::startToastTimer() {
  m_toastTimer.start(kToastTime, [this] {
    if (m_copyText) {
      showCopyTextProgress();
    } else if (m_photoJob != nullptr) {
      showPhotoJob();
    } else {
      m_toast.hide();
    }
  });
}

// Out of the current event: the button of the message it replaces may be what runs.
void FilesWindow::syncToast() {
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_window.updateInPlace([this](Renderer& renderer) {
      const std::unique_ptr<Node> old = m_toast.sync(renderer);
      m_window.input().forgetDetached(); // while the old capsule still lives
    });
  });
}
