#include "shell/shelf/held_files.h"

#include "net/uri.h"
#include "platform/drop_target.h"
#include "protocols/posix_publish_sync.h"

#include <algorithm>
#include <cerrno>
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
    bool captureName(const fs::path& name) {
      return name.native().starts_with("Shelf-") && !name.has_parent_path()
          && (name.extension() == ".txt" || name.extension() == ".png"
              || name.extension() == ".jpg" || name.extension() == ".webp");
    }
    bool sameFile(const struct stat& a, const struct stat& b) {
      return a.st_dev == b.st_dev && a.st_ino == b.st_ino && S_ISREG(a.st_mode) && S_ISREG(b.st_mode);
    }

    std::string suffix(std::string_view mime) {
      if (mime == "image/png") return ".png";
      if (mime == "image/jpeg") return ".jpg";
      if (mime == "image/webp") return ".webp";
      if (mime == "text/plain" || mime == "text/plain;charset=utf-8" || mime == "UTF8_STRING") return ".txt";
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

  bool needsPayload(std::string_view list) {
    const auto urls = uri::parseUriList(list);
    return !urls.empty() && std::ranges::all_of(urls, [](const auto& url) {
      return url.starts_with("https://") || url.starts_with("http://");
    });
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
      next.push_back({.path = path, .parked = now, .id = m_next++});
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

  std::size_t HeldFiles::restore(const Undo& removed) {
    std::size_t restored = 0;
    for (const auto& [index, entry, capture] : removed) {
      if (has(entry.path) || m_items.size() == kLimit || (capture && capture->deleting())
          || !setExpiry(entry.path, 0)) continue;
      m_items.insert(m_items.begin() + std::min(m_items.size(), index), {entry.path, entry.parked, m_next++});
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
    nlohmann::json doc{{"version", 1}, {"output", output}, {"right", right}, {"position", position},
                       {"held", nlohmann::json::array()}, {"owned", nlohmann::json::array()}};
    for (const auto& item : m_items) doc["held"].push_back({uri::fileUri(item.path.native()), item.parked});
    for (const auto& file : m_captures) {
      doc["owned"].push_back({file.path.filename().native(), file.device, file.inode, file.expires});
    }
    return doc.dump();
  }

  HeldFiles HeldFiles::read(const fs::path& file, const fs::path& root, bool* trusted) {
    HeldFiles result;
    std::error_code ec;
    if (trusted) {
      *trusted = false;
      const auto type = fs::symlink_status(file, ec).type();
      if (type == fs::file_type::not_found && (!ec || ec == std::errc::no_such_file_or_directory)) {
        *trusted = true;
        return result;
      }
      if (ec || type != fs::file_type::regular) return result;
    }
    const auto size = fs::file_size(file, ec);
    if (ec || !size || size > kMaxState) return result;
    std::ifstream stream(file);
    std::string raw(size, '\0');
    if (!stream.read(raw.data(), raw.size())) return result;
    try {
      const auto doc = nlohmann::json::parse(raw);
      if (doc.at("version") != 1) return {};
      result.right = doc.at("right").get<bool>();
      result.output = doc.at("output").get<std::string>();
      result.position = std::clamp(doc.at("position").get<double>(), 0.0, 1.0);
      for (const auto& entry : doc.at("held")) {
        auto path = uri::pathFromFileUri(entry.at(0).get<std::string>());
        if (path && validPath(*path) && !result.has(*path)) {
          result.m_items.push_back({*path, entry.at(1).get<Time>(), result.m_next++});
          if (result.m_items.size() == kLimit) break;
        }
      }
      for (const auto& item : doc.at("owned")) {
        const fs::path name = item.at(0).get<std::string>();
        if (!name.native().starts_with("Shelf-") || name.has_parent_path() || !validPath(root / name)) continue;
        Capture capture{root / name, item.at(1).get<Id>(), item.at(2).get<Id>(), item.at(3).get<Time>()};
        if (result.has(capture.path)) capture.expires = 0;
        if (result.m_captures.size() >= kMaxCaptures) return {};
        result.m_captures.push_back(capture);
      }
      if (trusted) *trusted = true;
    } catch (const nlohmann::json::exception&) {
      return {};
    }
    return result;
  }

  std::size_t byteLimit(std::string_view mime) {
    if (mime == uri::kUriListMime) return 256 * 1024;
    if (suffix(mime).empty()) return 0;
    return mime.starts_with("image/") ? 32 * kMiB : 4 * kMiB;
  }

  std::optional<Capture> importData(const fs::path& root, std::string_view mime, const std::string& bytes, Time now) {
    const auto ext = suffix(mime);
    if (ext.empty() || bytes.empty() || bytes.size() > byteLimit(mime) || !root.is_absolute()) return {};
    if (ext == ".txt" && !g_utf8_validate(bytes.data(), bytes.size(), nullptr)) return {};
    if (g_mkdir_with_parents(root.c_str(), 0700) != 0) return {};
    Directory dir(root);
    if (dir.fd < 0) return {};
    std::error_code ec;
    std::size_t total = bytes.size();
    std::size_t count = 0;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
      if (++count >= kMaxCaptures) return {};
      struct stat entry{};
      if (::fstatat(dir.fd, it->path().filename().c_str(), &entry, AT_SYMLINK_NOFOLLOW) != 0) return {};
      if (!S_ISREG(entry.st_mode)) continue;
      if (static_cast<std::size_t>(entry.st_size) > kQuota - total) return {};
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

  void recoverImports(const fs::path& root, const HeldFiles& files) {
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
        const bool recorded = files.has(path) || std::ranges::any_of(files.captures(), [&](const auto& owned) {
          return owned.path == path && owned.device == staged.st_dev && owned.inode == staged.st_ino;
        });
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
}
