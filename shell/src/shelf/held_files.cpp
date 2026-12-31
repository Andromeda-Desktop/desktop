#include "shelf/held_files.h"

#include "core/blocking_pool.h"
#include "core/files/file_info.h"
#include "net/uri.h"
#include "platform/drop_target.h"
#include "protocols/json_unknown_keys.h"
#include "protocols/posix_publish_sync.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <glib.h>
#include <nlohmann/json.hpp>
#include <ranges>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>

namespace shelf {
  namespace fs = std::filesystem;
  namespace {
    constexpr std::size_t kMiB = 1024 * 1024;
    constexpr std::size_t kQuota = 256 * kMiB;
    constexpr std::size_t kMaxCaptures = 4096;
    constexpr std::size_t kMaxState = 4 * kMiB;
    constexpr const char* kPending = ".andromeda-pending";
    // gvfs shows every network share as a folder of this one mount.
    constexpr const char* kGvfs = "gvfs";
    bool captureName(const fs::path& name) {
      return name.native().starts_with("Shelf-") && !name.has_parent_path()
          && (name.extension() == ".txt" || name.extension() == ".desktop" || name.extension() == ".png"
              || name.extension() == ".jpg" || name.extension() == ".webp");
    }
    bool sameFile(const struct stat& a, const struct stat& b) {
      return a.st_dev == b.st_dev && a.st_ino == b.st_ino && S_ISREG(a.st_mode) && S_ISREG(b.st_mode);
    }

    // The elements of a manifest entry past the `known` ones, and the entry with them put back.
    std::string beyond(const nlohmann::json& entry, std::size_t known) {
      if (entry.size() <= known) return {};
      auto rest = nlohmann::json::array();
      for (std::size_t i = known; i < entry.size(); ++i) rest.push_back(entry[i]);
      return rest.dump();
    }
    nlohmann::json withElements(const std::string& rest, nlohmann::json entry) {
      if (!rest.empty()) {
        for (auto& value : nlohmann::json::parse(rest)) entry.push_back(std::move(value));
      }
      return entry;
    }

    std::string suffix(std::string_view mime) {
      if (mime == "image/png") return ".png";
      if (mime == "image/jpeg") return ".jpg";
      if (mime == "image/webp") return ".webp";
      if (mime == kPlainMime || mime == kPlainUtf8Mime || mime == kUtf8StringMime) return ".txt";
      if (mime == kLinkMime) return ".desktop";
      return {};
    }

    struct Descriptor {
      explicit Descriptor(int opened) : fd(opened) {}
      Descriptor(const Descriptor&) = delete;
      Descriptor& operator=(const Descriptor&) = delete;
      ~Descriptor() { if (fd >= 0) ::close(fd); }
      const int fd;
    };

    struct Directory {
      explicit Directory(const fs::path& root) {
        if (root.is_absolute()) validate(::open(root.c_str(), O_NOFOLLOW | O_DIRECTORY | O_CLOEXEC | O_RDONLY));
      }
      Directory(const Directory& parent, const char* name) {
        if (parent.fd >= 0) validate(::openat(parent.fd, name, O_NOFOLLOW | O_DIRECTORY | O_CLOEXEC | O_RDONLY));
      }
      void validate(int opened) {
        fd = opened;
        struct stat info{};
        if (fd >= 0 && (::fstat(fd, &info) != 0 || info.st_uid != ::geteuid() || (info.st_mode & 0077) != 0)) {
          ::close(std::exchange(fd, -1));
        }
      }
      Directory(const Directory&) = delete;
      Directory& operator=(const Directory&) = delete;
      ~Directory() { if (fd >= 0) ::close(fd); }
      int fd = -1;
    };
  }

  std::optional<Time> HeldFiles::nextExpiry() const {
    std::optional<Time> next;
    for (const auto& item : m_captures) {
      if (item.expires > 0 && (!next || item.expires < *next)) next = item.expires;
    }
    return next;
  }

  bool validPath(const fs::path& path) {
    const auto& raw = path.native();
    return path.is_absolute() && raw.size() < 4096 && raw.find('\0') == std::string::npos
        && std::ranges::none_of(path, [](const auto& part) { return part == ".."; });
  }

  bool HeldFiles::has(const fs::path& path) const {
    return std::ranges::find(m_items, path, &Held::path) != m_items.end();
  }

  bool HeldFiles::setExpiry(const fs::path& path, Time deadline) {
    auto it = std::ranges::find(m_captures, path, &Capture::path);
    if (it == m_captures.end()) return true; // a user's file, not a Shelf capture
    auto generation = it->generation;
    if (!it->lease->compare_exchange_strong(generation, generation + 2)) return false;
    it->generation += 2;
    it->expires = deadline;
    return true;
  }

  Paths HeldFiles::park(const Paths& paths, Time now) {
    // Resolve the entire incoming group before eviction so a re-parked tail is not reported as evicted.
    Paths evicted;
    std::unordered_set<fs::path> seen;
    std::vector<Held> next;
    next.reserve(kLimit);
    for (const auto& path : paths) {
      if (next.size() == kLimit) break;
      if (!validPath(path) || seen.contains(path) || !setExpiry(path, 0)) continue;
      seen.insert(path);
      const auto was = std::ranges::find(m_items, path, &Held::path);
      next.push_back({.path = path, .parked = now, .id = m_next++, .more = was == m_items.end() ? std::string() : was->more});
    }
    for (auto& item : m_items) {
      if (seen.contains(item.path)) continue;
      if (next.size() < kLimit) next.push_back(std::move(item));
      else {
        evicted.push_back(item.path);
        setExpiry(item.path, now + kRetention);
      }
    }
    m_items = std::move(next);
    std::ranges::reverse(evicted);
    return evicted;
  }

  bool HeldFiles::renamed(const fs::path& from, const fs::path& to) {
    if (from == to || !validPath(to) || from.parent_path() != to.parent_path() || !has(from)) return false;
    std::erase_if(m_items, [&](const Held& item) { return item.path == to; });
    auto entry = std::ranges::find(m_items, from, &Held::path);
    entry->path = to;
    entry->id = m_next++;
    std::erase_if(m_captures, [&](const Capture& file) { return file.path == from || file.path == to; });
    return true;
  }

  void HeldFiles::keep(Capture capture, Time now) {
    capture.expires = now + kRetention;
    capture.pending.reset();
    m_captures.push_back(std::move(capture));
  }

  Undo HeldFiles::remove(const std::vector<Id>& ids, Time now) {
    const std::unordered_set<Id> selected(ids.begin(), ids.end());
    Undo removed;
    std::size_t i = 0;
    std::erase_if(m_items, [&](const Held& item) {
      const bool take = selected.contains(item.id);
      if (take) {
        setExpiry(item.path, now + kRetention);
        const auto capture = std::ranges::find(m_captures, item.path, &Capture::path);
        removed.push_back({i, item, capture == m_captures.end() ? std::nullopt : std::optional(*capture)});
      }
      ++i;
      return take;
    });
    return removed;
  }

  bool HeldFiles::onDrives(const std::vector<std::pair<Id, fs::path>>& drives) {
    bool changed = false;
    for (const auto& [id, drive] : drives) {
      const auto item = std::ranges::find(m_items, id, &Held::id);
      if (item != m_items.end() && std::exchange(item->drive, drive) != drive) changed = true;
    }
    return changed;
  }

  std::size_t HeldFiles::restore(const Undo& removed) {
    std::size_t restored = 0;
    for (const auto& [index, entry, capture] : removed) {
      if (has(entry.path) || m_items.size() == kLimit || (capture && capture->deleting())
          || !setExpiry(entry.path, 0)) continue;
      m_items.insert(m_items.begin() + std::min(m_items.size(), index),
                     {entry.path, entry.parked, m_next++, entry.drive, entry.more});
      ++restored;
    }
    return restored;
  }

  std::vector<Id> HeldFiles::ids() const {
    std::vector<Id> ids;
    for (const auto& item : m_items) ids.push_back(item.id);
    return ids;
  }

  std::string HeldFiles::uris(const std::vector<Id>& ids) const {
    std::vector<std::string> list;
    for (Id id : ids) {
      const auto it = std::ranges::find(m_items, id, &Held::id);
      if (it != m_items.end()) list.push_back(uri::fileUri(it->path.native()));
    }
    return uri::joinUriList(list);
  }

  void Transfer::release(std::uint32_t id, bool dropped, bool alt) {
    if (drag && *drag == id) {
      released = dropped && !alt;
      drag.reset();
    }
  }

  Undo Transfer::finish(HeldFiles& files, bool performed, bool finished, std::uint32_t action, Time now) {
    if (!std::exchange(released, false) || !performed || !finished || (action != DropCopy && action != DropMove)) return {};
    return files.remove(ids, now);
  }

  std::string HeldFiles::encode() const {
    nlohmann::json doc = andromeda::withKeys(m_more, {{"version", 1}, {"output", output}, {"right", right},
        {"position", position}, {"held", nlohmann::json::array()}, {"owned", nlohmann::json::array()}});
    for (const auto& item : m_items) {
      auto held = nlohmann::json::array({uri::fileUri(item.path.native()), item.parked});
      // The drive's place is taken before a newer version's elements, also when there is none.
      if (!item.drive.empty() || !item.more.empty()) {
        held.push_back(item.drive.empty() ? std::string() : uri::fileUri(item.drive.native()));
      }
      doc["held"].push_back(withElements(item.more, std::move(held)));
    }
    for (const auto& file : m_captures) {
      doc["owned"].push_back(
          withElements(file.more, {file.path.filename().native(), file.device, file.inode, file.expires}));
    }
    return doc.dump();
  }

  HeldFiles HeldFiles::read(const andromeda::StateFile& file, const fs::path& root, bool* trusted) {
    HeldFiles result;
    std::error_code ec;
    const auto raw = file.read(kMaxState);
    if (raw && !result.decode(*raw, root)) {
      file.damaged("it is not a whole Shelf manifest of this version");
    }
    // A link that leads nowhere, such as to a drive that is away, has a manifest that was not read.
    if (trusted) *trusted = file.whole() && (raw || !fs::is_symlink(fs::symlink_status(file.path(), ec)));
    return result;
  }

  bool HeldFiles::decode(const std::string& text, const fs::path& root) {
    const auto doc = nlohmann::json::parse(text, nullptr, false);
    if (!doc.is_object() || !doc.contains("version") || doc["version"] != 1) return false;
    bool whole = true;
    const auto part = [&whole](auto&& take) {
      try {
        take();
      } catch (const nlohmann::json::exception&) {
        whole = false;
      }
    };
    m_more = andromeda::unknownKeys(doc, {"version", "output", "right", "position", "held", "owned"});
    part([&] { right = doc.at("right").get<bool>(); });
    part([&] { output = doc.at("output").get<std::string>(); });
    part([&] { position = std::clamp(doc.at("position").get<double>(), 0.0, 1.0); });
    part([&] { whole = whole && doc.at("held").is_array() && doc.at("owned").is_array(); });
    for (const auto& entry : doc.value("held", nlohmann::json::array())) {
      part([&] {
        const auto path = uri::pathFromFileUri(entry.at(0).get<std::string>());
        if (!path || !validPath(*path) || has(*path) || m_items.size() == kLimit) {
          whole = false;
          return;
        }
        fs::path drive;
        if (entry.size() > 2) drive = uri::pathFromFileUri(entry.at(2).get<std::string>()).value_or("");
        const Time parked = entry.at(1).get<Time>();
        m_items.push_back({*path, parked, m_next++, std::move(drive), beyond(entry, 3)});
      });
    }
    for (const auto& item : doc.value("owned", nlohmann::json::array())) {
      part([&] {
        const fs::path name = item.at(0).get<std::string>();
        if (!name.native().starts_with("Shelf-") || name.has_parent_path() || !validPath(root / name)
            || m_captures.size() >= kMaxCaptures) {
          whole = false;
          return;
        }
        Capture capture{root / name, item.at(1).get<Id>(), item.at(2).get<Id>(), item.at(3).get<Time>()};
        capture.more = beyond(item, 4);
        if (has(capture.path)) capture.expires = 0;
        m_captures.push_back(capture);
      });
    }
    return whole;
  }

  std::optional<fs::path> driveOf(const fs::path& path) {
    std::error_code ec;
    // A held drive is its own mount point; a link is where the link is.
    fs::path at = fs::canonical(fs::is_directory(fs::symlink_status(path, ec)) ? path : path.parent_path(), ec);
    struct stat here{};
    if (ec || ::stat(at.c_str(), &here) != 0) return std::nullopt;
    for (fs::path below; at.has_relative_path(); at = at.parent_path()) {
      struct stat above{};
      if (::stat(at.parent_path().c_str(), &above) != 0) return std::nullopt;
      if (above.st_dev != here.st_dev) return at.filename() == kGvfs && !below.empty() ? below : at;
      below = at;
    }
    return fs::path{};
  }

  bool mounted(const fs::path& drive) {
    struct stat here{};
    struct stat above{};
    if (::stat(drive.c_str(), &here) != 0 || ::stat(drive.parent_path().c_str(), &above) != 0) return false;
    return here.st_dev != above.st_dev || drive.parent_path().filename() == kGvfs;
  }

  Presence look(const std::vector<Held>& items) {
    Presence found;
    for (const auto& item : items) {
      std::error_code ec;
      const bool there = fs::symlink_status(item.path, ec).type() != fs::file_type::not_found;
      // A held drive can leave its empty folder behind.
      if (there && (item.path != item.drive || mounted(item.drive))) {
        if (auto drive = driveOf(item.path); drive && *drive != item.drive) {
          found.drives.emplace_back(item.id, std::move(*drive));
        }
      } else if (item.drive.empty() || mounted(item.drive)) {
        found.gone.push_back(item.id);
      } else {
        found.away.insert(item.path);
      }
    }
    return found;
  }

  std::size_t byteLimit(std::string_view mime) {
    if (mime == uri::kUriListMime) return 256 * 1024;
    if (mime == kMozUrlMime || mime == kHtmlMime) return 4 * kMiB;
    if (suffix(mime).empty()) return 0;
    return mime.starts_with("image/") ? 32 * kMiB : 4 * kMiB;
  }

  std::optional<Capture> importData(const fs::path& root, std::string_view mime, const std::string& bytes, Time now,
                                    bool* full) {
    const auto ext = suffix(mime);
    if (ext.empty() || bytes.empty() || bytes.size() > byteLimit(mime) || !root.is_absolute()) return {};
    if ((ext == ".txt" || ext == ".desktop") && !g_utf8_validate(bytes.data(), bytes.size(), nullptr)) return {};
    if (g_mkdir_with_parents(root.c_str(), 0700) != 0) return {};
    Directory dir(root);
    if (dir.fd < 0) return {};
    std::error_code ec;
    std::size_t total = bytes.size();
    std::size_t count = 0;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
      if (++count >= kMaxCaptures) {
        if (full) *full = true;
        return {};
      }
      struct stat entry{};
      if (::fstatat(dir.fd, it->path().filename().c_str(), &entry, AT_SYMLINK_NOFOLLOW) != 0) return {};
      if (!S_ISREG(entry.st_mode)) continue;
      if (static_cast<std::size_t>(entry.st_size) > kQuota - total) {
        if (full) *full = true;
        return {};
      }
      total += entry.st_size;
    }
    if (ec) return {};
    if (::mkdirat(dir.fd, kPending, 0700) != 0 && errno != EEXIST) return {};
    Directory pending(dir, kPending);
    if (pending.fd < 0) return {};
    const std::string name = "Shelf-" + std::to_string(now) + "-" + std::to_string(g_random_int()) + ext;
    auto lock = std::make_shared<Descriptor>(
        ::openat(pending.fd, name.c_str(), O_CREAT | O_WRONLY | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    const int fd = lock->fd;
    if (fd < 0) return {};
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
      (void)::unlinkat(pending.fd, name.c_str(), 0);
      return {};
    }
    std::size_t offset = 0;
    while (offset < bytes.size()) {
      const auto written = ::write(fd, bytes.data() + offset, bytes.size() - offset);
      if (written < 0 && errno == EINTR) continue;
      if (written <= 0) break;
      offset += written;
    }
    struct stat info{};
    const bool complete = offset == bytes.size() && ::fstat(fd, &info) == 0 && andromeda::syncPublicationFd(fd, root);
    if (complete && andromeda::syncPublicationFd(pending.fd, root)
        && ::linkat(pending.fd, name.c_str(), dir.fd, name.c_str(), 0) == 0) {
      // A process that stops here leaves a journal link, and no successful receipt.
      if (andromeda::syncPublicationFd(dir.fd, root)) {
        Capture capture{root / name, info.st_dev, info.st_ino};
        capture.pending = std::move(lock);
        return capture;
      }
      return {}; // recovery still has both links; do not lose the ownership marker
    }
    ::unlinkat(pending.fd, name.c_str(), 0);
    return {};
  }

  bool settleImport(const fs::path& root, const Capture& capture) {
    if (capture.path.parent_path() != root || !captureName(capture.path.filename())) return false;
    Directory dir(root);
    Directory pending(dir, kPending);
    if (pending.fd < 0) return false;
    const auto name = capture.path.filename();
    struct stat entry{};
    struct stat staged{};
    if (::fstatat(dir.fd, name.c_str(), &entry, AT_SYMLINK_NOFOLLOW) != 0
        || ::fstatat(pending.fd, name.c_str(), &staged, AT_SYMLINK_NOFOLLOW) != 0
        || !sameFile(entry, staged) || staged.st_ino != capture.inode || staged.st_dev != capture.device) {
      return false;
    }
    return ::unlinkat(pending.fd, name.c_str(), 0) == 0;
  }

  void recoverImports(const fs::path& root, const HeldFiles& files, bool whole) {
    Directory dir(root);
    Directory pending(dir, kPending);
    if (pending.fd < 0) return;
    const int iteratorFd = ::fcntl(pending.fd, F_DUPFD_CLOEXEC, 0);
    if (iteratorFd < 0) return;
    DIR* entries = ::fdopendir(iteratorFd);
    if (entries == nullptr) {
      ::close(iteratorFd);
      return;
    }
    while (const dirent* entry = ::readdir(entries)) {
      const fs::path name = entry->d_name;
      if (!captureName(name)) continue;
      const Descriptor lock(::openat(pending.fd, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
      struct stat staged{};
      if (lock.fd < 0 || ::flock(lock.fd, LOCK_EX | LOCK_NB) != 0 || ::fstat(lock.fd, &staged) != 0
          || !S_ISREG(staged.st_mode)
          || (staged.st_mode & 0077) != 0 || staged.st_uid != ::geteuid()) continue;
      struct stat installed{};
      if (::fstatat(dir.fd, name.c_str(), &installed, AT_SYMLINK_NOFOLLOW) == 0) {
        const auto path = root / name;
        // A manifest that was not read whole may record any of them.
        const auto owns = [&](const auto& owned) {
          return owned.path == path && owned.device == staged.st_dev && owned.inode == staged.st_ino;
        };
        const bool recorded = !whole || files.has(path) || std::ranges::any_of(files.captures(), owns);
        // Never delete a replacement or a path referenced by the manifest. An unrecorded final may be
        // removed only when the private staging link proves it is the capture left by our own import.
        if (!recorded && sameFile(installed, staged) && ::unlinkat(dir.fd, name.c_str(), 0) != 0) continue;
      } else if (errno != ENOENT) {
        continue;
      }
      (void)::unlinkat(pending.fd, name.c_str(), 0);
    }
    ::closedir(entries);
  }

  std::vector<Capture> purge(const fs::path& root, const std::vector<Capture>& files, Time now) {
    std::vector<Capture> removed;
    Directory dir(root);
    if (dir.fd < 0) return removed;
    for (const auto& item : files) {
      if (item.expires <= 0 || item.expires > now || item.path.parent_path() != root) continue;
      const auto name = item.path.filename();
      if (!name.native().starts_with("Shelf-")) continue;
      auto generation = item.generation;
      if (!item.lease->compare_exchange_strong(generation, generation + 1)) continue;
      bool forget = false;
      struct stat info{};
      if (::fstatat(dir.fd, name.c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0) {
        forget = errno == ENOENT;
      } else if (!S_ISREG(info.st_mode) || item.device != info.st_dev || item.inode != info.st_ino
                 || ::unlinkat(dir.fd, name.c_str(), 0) == 0) {
        forget = true;
      }
      if (forget) removed.push_back(item); // keep the claim through main-loop forget and old Undo tickets
      else item.lease->store(item.generation);
    }
    return removed;
  }

  void HeldFiles::forget(const std::vector<Capture>& expired) {
    for (const auto& item : expired) std::erase(m_captures, item);
  }

  namespace {
    constexpr std::size_t kPreviewLines = 4;
    constexpr std::size_t kLinkFileBytes = 64 * 1024;
    constexpr const char* kEntry = "Desktop Entry";

    bool blank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

    bool sameText(std::string_view a, std::string_view b) {
      return std::ranges::equal(a, b, [](char x, char y) { return g_ascii_tolower(x) == g_ascii_tolower(y); });
    }

    std::string_view trimmed(std::string_view text) {
      while (!text.empty() && blank(text.front())) text.remove_prefix(1);
      while (!text.empty() && blank(text.back())) text.remove_suffix(1);
      return text;
    }

    std::string cut(std::string_view text, std::size_t cap) {
      if (text.size() <= cap) return std::string(text);
      while (cap > 0 && (static_cast<unsigned char>(text[cap]) & 0xC0U) == 0x80U) --cap;
      return std::string(text.substr(0, cap));
    }

    std::string tidy(std::string_view text, std::size_t cap) {
      std::string out;
      bool space = false;
      for (const char c : text) {
        if (blank(c)) {
          space = !out.empty();
          continue;
        }
        if (space) out += ' ';
        space = false;
        out += c;
      }
      return cut(out, cap);
    }

    std::string_view hostOf(std::string_view url) {
      const auto scheme = url.find("://");
      if (scheme == std::string_view::npos) return {};
      url.remove_prefix(scheme + 3);
      url = url.substr(0, url.find_first_of("/?#"));
      if (const auto at = url.rfind('@'); at != std::string_view::npos) url.remove_prefix(at + 1);
      if (url.starts_with('[')) return url.substr(0, url.find(']') == std::string_view::npos ? url.size() : url.find(']') + 1);
      return url.substr(0, url.find(':'));
    }

    std::string readCapped(const fs::path& path, std::size_t cap) {
      std::error_code ec;
      const auto size = fs::file_size(path, ec);
      if (ec) return {};
      std::string data(std::min<std::uintmax_t>(size, cap), '\0');
      std::ifstream stream(path, std::ios::binary);
      stream.read(data.data(), static_cast<std::streamsize>(data.size()));
      data.resize(static_cast<std::size_t>(std::max<std::streamsize>(stream.gcount(), 0)));
      return data;
    }

    struct KeyFile {
      KeyFile() : file(g_key_file_new()) {}
      KeyFile(const KeyFile&) = delete;
      KeyFile& operator=(const KeyFile&) = delete;
      ~KeyFile() { g_key_file_free(file); }
      std::string get(const char* key) const {
        GError* error = nullptr;
        gchar* value = g_key_file_get_string(file, kEntry, key, &error);
        if (error) g_error_free(error);
        std::string text = value ? value : "";
        g_free(value);
        return text;
      }
      GKeyFile* file;
    };

    Piece linkPiece(const std::string& url, const std::string& title) {
      KeyFile entry;
      g_key_file_set_string(entry.file, kEntry, "Type", "Link");
      g_key_file_set_string(entry.file, kEntry, "Version", "1.0");
      g_key_file_set_string(entry.file, kEntry, "Name", title.c_str());
      g_key_file_set_string(entry.file, kEntry, "URL", url.c_str());
      gsize length = 0;
      gchar* data = g_key_file_to_data(entry.file, &length, nullptr);
      Piece piece{kLinkMime, data ? std::string(data, length) : std::string()};
      g_free(data);
      return piece;
    }

    Piece webLink(std::string_view url, std::string_view title) {
      std::string name = tidy(title, kMaxTitle);
      if (name.empty()) name = std::string(hostOf(url));
      return linkPiece(std::string(url), name);
    }

    bool describeLink(std::string_view data, Detail& detail) {
      KeyFile entry;
      if (!g_key_file_load_from_data(entry.file, data.data(), data.size(), G_KEY_FILE_NONE, nullptr)) return false;
      const auto url = entry.get("URL");
      if (entry.get("Type") != "Link" || !isWebUrl(url)) return false;
      detail.kind = Kind::Link;
      detail.url = url;
      detail.title = tidy(entry.get("Name"), kMaxTitle);
      return true;
    }

    void describeText(std::string_view data, Detail& detail) {
      detail.kind = Kind::Text;
      for (const char c : data) {
        if ((static_cast<unsigned char>(c) & 0xC0U) != 0x80U) ++detail.characters;
      }
      std::string_view rest = data;
      std::string preview;
      for (std::size_t line = 0; line < kPreviewLines && !rest.empty() && preview.size() < kPreviewBytes; ++line) {
        const auto end = rest.find('\n');
        auto row = rest.substr(0, end);
        rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
        if (!row.empty() && row.back() == '\r') row.remove_suffix(1);
        if (line > 0) preview += '\n';
        preview += cut(row, kPreviewBytes);
      }
      detail.text = cut(preview, kPreviewBytes);
    }

    std::string toUtf8(std::string_view raw) {
      bool wide = false;
      bool big = false;
      std::size_t skip = 0;
      const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(raw[i]); };
      if (raw.size() >= 2 && byte(0) == 0xFF && byte(1) == 0xFE) {
        wide = true;
        skip = 2;
      } else if (raw.size() >= 2 && byte(0) == 0xFE && byte(1) == 0xFF) {
        wide = big = true;
        skip = 2;
      } else if (raw.size() >= 2) {
        std::size_t odd = 0;
        std::size_t even = 0;
        for (std::size_t i = 0; i < std::min<std::size_t>(raw.size(), 64); ++i) {
          if (raw[i] == '\0') ++(i % 2 == 1 ? odd : even);
        }
        wide = odd + even > 0;
        big = even > odd;
      }
      if (!wide) {
        if (raw.starts_with("\xEF\xBB\xBF")) raw.remove_prefix(3);
        return g_utf8_validate(raw.data(), static_cast<gssize>(raw.size()), nullptr) ? std::string(raw) : std::string();
      }
      std::vector<gunichar2> units((raw.size() - skip) / 2);
      for (std::size_t i = 0; i < units.size(); ++i) {
        const auto first = byte(skip + 2 * i);
        const auto second = byte(skip + 2 * i + 1);
        units[i] = static_cast<gunichar2>(big ? (first << 8U | second) : (second << 8U | first));
      }
      GError* error = nullptr;
      gchar* text = g_utf16_to_utf8(units.data(), static_cast<glong>(units.size()), nullptr, nullptr, &error);
      if (error) g_error_free(error);
      std::string out = text ? text : "";
      g_free(text);
      return out;
    }

    std::string utf16le(std::string_view text) {
      glong count = 0;
      gunichar2* units = g_utf8_to_utf16(text.data(), static_cast<glong>(text.size()), nullptr, &count, nullptr);
      std::string out;
      for (glong i = 0; units && i < count; ++i) {
        out += static_cast<char>(units[i] & 0xFFU);
        out += static_cast<char>(units[i] >> 8U);
      }
      g_free(units);
      return out;
    }

    std::string decodeEntities(std::string_view text) {
      std::string out;
      out.reserve(text.size());
      for (std::size_t i = 0; i < text.size();) {
        if (text[i] != '&') {
          out += text[i++];
          continue;
        }
        const auto window = text.substr(i + 1, 10);
        const auto semi = window.find(';');
        const auto name = semi == std::string_view::npos ? std::string_view{} : window.substr(0, semi);
        std::string value;
        if (name == "amp") value = "&";
        else if (name == "lt") value = "<";
        else if (name == "gt") value = ">";
        else if (name == "quot") value = "\"";
        else if (name == "apos") value = "'";
        else if (name == "nbsp") value = " ";
        else if (name.size() > 1 && name[0] == '#') {
          const bool hex = name[1] == 'x' || name[1] == 'X';
          const auto digits = name.substr(hex ? 2 : 1);
          gunichar code = 0;
          const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), code, hex ? 16 : 10);
          if (error == std::errc{} && end == digits.data() + digits.size() && g_unichar_validate(code) && code != 0) {
            char buffer[8];
            value.assign(buffer, static_cast<std::size_t>(g_unichar_to_utf8(code, buffer)));
          }
        }
        if (value.empty()) {
          out += text[i++];
          continue;
        }
        out += value;
        i += name.size() + 2;
      }
      return out;
    }

    struct Flow {
      std::string out;
      bool space = false;
      int breaks = 0;
      void put(std::string_view text) {
        for (const char c : text) {
          if (blank(c)) {
            space = true;
            continue;
          }
          if (!out.empty()) {
            if (breaks > 0) out.append(breaks > 1 ? 2 : 1, '\n');
            else if (space) out += ' ';
          }
          space = false;
          breaks = 0;
          out += c;
        }
      }
      void block(int level) { breaks = std::max(breaks, level); }
      void lineBreak() { breaks = std::min(breaks + 1, 2); }
    };

    int blockLevel(std::string_view name) {
      for (const auto tag : {"p", "h1", "h2", "h3", "h4", "h5", "h6", "blockquote", "pre", "ul", "ol", "table", "hr",
                             "section", "article", "header", "footer"}) {
        if (name == tag) return 2;
      }
      for (const auto tag : {"div", "li", "tr", "dd", "dt", "nav", "form"}) {
        if (name == tag) return 1;
      }
      return 0;
    }

    std::optional<std::string> attribute(std::string_view tag, std::string_view want) {
      std::size_t i = 0;
      const std::size_t n = tag.size();
      while (i < n && !blank(tag[i])) ++i;
      while (i < n) {
        while (i < n && (blank(tag[i]) || tag[i] == '/')) ++i;
        const auto start = i;
        while (i < n && !blank(tag[i]) && tag[i] != '=' && tag[i] != '/') ++i;
        const auto key = tag.substr(start, i - start);
        while (i < n && blank(tag[i])) ++i;
        std::string_view value;
        if (i < n && tag[i] == '=') {
          ++i;
          while (i < n && blank(tag[i])) ++i;
          if (i < n && (tag[i] == '"' || tag[i] == '\'')) {
            const char quote = tag[i++];
            const auto close = std::min(tag.find(quote, i), n);
            value = tag.substr(i, close - i);
            i = std::min(close + 1, n);
          } else {
            const auto first = i;
            while (i < n && !blank(tag[i])) ++i;
            value = tag.substr(first, i - first);
          }
        }
        if (sameText(key, want)) return decodeEntities(value);
      }
      return std::nullopt;
    }

    std::size_t closing(std::string_view html, std::size_t from, std::string_view name) {
      for (auto at = html.find("</", from); at != std::string_view::npos; at = html.find("</", at + 2)) {
        if (sameText(html.substr(at + 2, name.size()), name)) return at;
      }
      return html.size();
    }

    struct Scrape {
      Flow all;
      Flow anchor;
      std::string href;
      int anchors = 0;
      bool outside = false;
    };

    Scrape scrape(std::string_view html) {
      Scrape page;
      bool inAnchor = false;
      const auto text = [&](std::string_view raw) {
        const auto decoded = decodeEntities(raw);
        page.all.put(decoded);
        if (inAnchor) page.anchor.put(decoded);
        else if (decoded.find_first_not_of(" \t\r\n\f\v") != std::string::npos) page.outside = true;
      };
      std::size_t i = 0;
      while (i < html.size()) {
        const auto open = html.find('<', i);
        text(html.substr(i, open == std::string_view::npos ? std::string_view::npos : open - i));
        if (open == std::string_view::npos) break;
        if (html.substr(open).starts_with("<!--")) {
          const auto end = html.find("-->", open + 4);
          if (end == std::string_view::npos) break;
          i = end + 3;
          continue;
        }
        const auto close = html.find('>', open + 1);
        if (close == std::string_view::npos) {
          text(html.substr(open));
          break;
        }
        auto tag = html.substr(open + 1, close - open - 1);
        i = close + 1;
        const bool ending = tag.starts_with('/');
        if (ending) tag.remove_prefix(1);
        std::string name;
        for (const char c : tag.substr(0, 12)) {
          if (!g_ascii_isalnum(c)) break;
          name += static_cast<char>(g_ascii_tolower(c));
        }
        if (name.empty()) continue;
        if (!ending && (name == "script" || name == "style")) {
          const auto end = closing(html, i, name);
          const auto after = html.find('>', end);
          i = after == std::string_view::npos ? html.size() : after + 1;
        } else if (name == "a") {
          if (ending) inAnchor = false;
          else if (const auto href = attribute(tag, "href"); href && !inAnchor) {
            inAnchor = true;
            ++page.anchors;
            page.href = *href;
          }
        } else if (name == "br") {
          page.all.lineBreak();
          if (inAnchor) page.anchor.lineBreak();
        } else if (const int level = blockLevel(name); level > 0) {
          page.all.block(level);
          if (inAnchor) page.anchor.block(level);
        }
      }
      return page;
    }

    std::vector<Piece> fromHtml(std::string_view bytes, Reason& refusal) {
      const auto html = toUtf8(bytes);
      if (html.empty()) {
        refusal = Reason::Refused;
        return {};
      }
      const auto page = scrape(html);
      if (page.anchors == 1 && !page.outside && isWebUrl(page.href)) return {webLink(page.href, page.anchor.out)};
      if (page.all.out.empty()) {
        refusal = Reason::Refused;
        return {};
      }
      return {{kPlainMime, page.all.out}};
    }

    std::vector<Piece> fromMozUrl(std::string_view bytes, Reason& refusal) {
      const auto text = toUtf8(bytes);
      std::vector<std::string_view> lines;
      for (std::string_view rest = text; !rest.empty() && lines.size() < 2 * kLimit;) {
        const auto end = rest.find('\n');
        auto line = rest.substr(0, end);
        rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        lines.push_back(line);
      }
      std::vector<Piece> pieces;
      for (std::size_t i = 0; i < lines.size(); i += 2) {
        if (isWebUrl(lines[i])) pieces.push_back(webLink(lines[i], i + 1 < lines.size() ? lines[i + 1] : ""));
      }
      if (pieces.empty()) refusal = Reason::OnlyWeb;
      return pieces;
    }

    std::string readText(const fs::path& path) { return readCapped(path, 4 * kMiB); }

    std::string joined(const std::vector<Source>& items) {
      std::string out;
      for (const auto& item : items) {
        if (item.kind == Kind::File) continue;
        if (!out.empty()) out += '\n';
        out += item.kind == Kind::Link ? item.url : readText(item.path);
      }
      return out;
    }

    bool plainFamily(std::string_view mime) {
      return mime == kPlainMime || mime == kPlainUtf8Mime || mime == kUtf8StringMime;
    }
  }

  bool isWebUrl(std::string_view url) {
    if (url.empty() || url.size() > kMaxUrl || !g_utf8_validate(url.data(), static_cast<gssize>(url.size()), nullptr)) {
      return false;
    }
    if (std::ranges::any_of(url, [](char c) { return static_cast<unsigned char>(c) <= 0x20 || c == 0x7F; })) return false;
    const auto scheme = url.substr(0, url.find("://"));
    return (sameText(scheme, "http") || sameText(scheme, "https")) && !hostOf(url).empty();
  }

  Detail describe(const fs::path& path, bool capture) {
    Detail detail;
    std::error_code ec;
    if (capture && fs::symlink_status(path, ec).type() == fs::file_type::regular && !ec) {
      const auto ext = path.extension();
      if (ext == ".txt") describeText(readCapped(path, 4 * kMiB), detail);
      else if (ext == ".desktop") describeLink(readCapped(path, kLinkFileBytes), detail);
    }
    const auto status = fs::status(path, ec);
    if (ec) return detail;
    detail.directory = status.type() == fs::file_type::directory;
    if (status.type() == fs::file_type::regular) {
      const auto size = fs::file_size(path, ec);
      if (!ec) detail.bytes = size;
    }
    if (auto info = statFile(path)) detail.info = std::make_shared<const FileInfo>(std::move(*info));
    return detail;
  }

  std::vector<Piece> intake(std::string_view mime, std::string_view bytes, Reason& refusal) {
    refusal = Reason::None;
    std::vector<Piece> pieces;
    if (bytes.empty() || bytes.size() > byteLimit(mime)) {
      refusal = Reason::Refused;
    } else if (mime == uri::kUriListMime) {
      const auto urls = uri::parseUriList(bytes);
      if (urls.empty() || !std::ranges::all_of(urls, [](const auto& url) { return isWebUrl(url); })) refusal = Reason::OnlyWeb;
      for (std::size_t i = 0; refusal == Reason::None && i < urls.size() && i < kLimit; ++i) pieces.push_back(webLink(urls[i], ""));
    } else if (mime == kMozUrlMime) {
      return fromMozUrl(bytes, refusal);
    } else if (mime == kHtmlMime) {
      return fromHtml(bytes, refusal);
    } else if (plainFamily(mime)) {
      const auto text = trimmed(bytes);
      if (text.empty()) refusal = Reason::Refused;
      else if (isWebUrl(text)) pieces.push_back(webLink(text, ""));
      else pieces.push_back({std::string(mime), std::string(bytes)});
    } else {
      refusal = Reason::Refused;
    }
    return pieces;
  }

  Payload payloadOf(std::vector<Source> items) {
    Payload payload;
    if (items.empty()) return payload;
    const bool files = std::ranges::all_of(items, [](const auto& item) { return item.kind == Kind::File; });
    const bool single = items.size() == 1 && !files;
    if (files) payload.mimes = {uri::kUriListMime};
    else if (single && items[0].kind == Kind::Link) payload.mimes = {uri::kUriListMime, kMozUrlMime, kPlainUtf8Mime};
    else if (single) payload.mimes = {kPlainUtf8Mime, kPlainMime, kUtf8StringMime, uri::kUriListMime};
    else payload.mimes = {uri::kUriListMime, kPlainUtf8Mime, kPlainMime};
    const auto sources = std::make_shared<const std::vector<Source>>(std::move(items));
    const auto reads = [sources](std::string_view mime) {
      return plainFamily(mime) && std::ranges::any_of(*sources, [](const auto& item) { return item.kind == Kind::Text; });
    };
    const auto build = [sources, files](const std::string& mime) -> std::string {
      if (mime == uri::kUriListMime) {
        std::vector<std::string> list;
        for (const auto& item : *sources) list.push_back(item.kind == Kind::Link ? item.url : uri::fileUri(item.path.native()));
        return uri::joinUriList(list);
      }
      if (files) return {};
      if (mime == kMozUrlMime) {
        const auto& link = sources->front();
        return utf16le(link.url + "\n" + (link.title.empty() ? std::string(hostOf(link.url)) : link.title));
      }
      if (plainFamily(mime)) return joined(*sources);
      return {};
    };
    payload.data = build;
    const auto token = std::make_shared<int>(0);
    payload.later = [sources, build, reads, token](const std::string& mime,
                                                   std::function<void(const std::string&)> reply) {
      if (!reads(mime)) return reply(build(mime));
      std::vector<std::filesystem::path> read;
      for (const auto& item : *sources) {
        if (item.kind == Kind::Text) read.push_back(item.path);
      }
      BlockingPool::instance().run<std::string>(
          read, token, [build, mime] { return build(mime); },
          [reply = std::move(reply)](std::string bytes) { reply(bytes); });
    };
    return payload;
  }
}
