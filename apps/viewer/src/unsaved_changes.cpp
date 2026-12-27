#include "unsaved_changes.h"

#include "annotations.h"
#include "protocols/async_file_writer.h"
#include "core/log.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <dirent.h>
#include <fcntl.h>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace viewer {

  namespace {
    using Sent = preview::HelperClient::Sent;
    constexpr Logger kLog("viewer");

    // changes: Head, the path, then for each change a Record, its payload and its body. This machine writes and reads
    // it, so numbers are as they lie in memory. Another meaning of a number in preview::op needs another kMagic.
    constexpr const char* kChanges = "changes";
    constexpr const char* kDocument = "document.pdf";
    constexpr std::array<char, 8> kMagic{'a', 'd', 'v', 'u', 'n', 's', '0', '1'};
    constexpr std::uint64_t kNone = UINT64_MAX;
    constexpr std::size_t kMostPath = 1U << 16;
    // A document that is gone may come back with its drive.
    constexpr std::chrono::hours kMissingFor{24 * 30};

    struct Head {
      std::array<char, 8> magic = kMagic;
      std::uint64_t tried = 0;
      std::uint64_t savedDepth = kNone;
      std::uint64_t hasFile = 0;
      std::uint64_t device = 0;
      std::uint64_t inode = 0;
      std::int64_t size = 0;
      std::int64_t mtimeNs = 0;
      std::uint64_t path = 0;
    };

    struct Record {
      preview::HelperMsg msg;
      std::uint64_t payload = 0;
      std::uint64_t body = kNone;
    };

    bool writeAll(int fd, const void* data, std::size_t size) {
      const auto* at = static_cast<const char*>(data);
      while (size > 0) {
        const ssize_t n = write(fd, at, size);
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (n <= 0) {
          return false;
        }
        at += n;
        size -= static_cast<std::size_t>(n);
      }
      return true;
    }

    bool readAll(int fd, void* data, std::size_t size) {
      auto* at = static_cast<char*>(data);
      while (size > 0) {
        const ssize_t n = read(fd, at, size);
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (n <= 0) {
          return false;
        }
        at += n;
        size -= static_cast<std::size_t>(n);
      }
      return true;
    }

    // All of `from`, whatever its offset is. A file system that can shares the blocks.
    bool copyAll(int from, int to, std::uint64_t size) {
      off64_t at = 0;
      std::vector<char> bytes;
      while (static_cast<std::uint64_t>(at) < size) {
        const std::uint64_t left = size - static_cast<std::uint64_t>(at);
        if (bytes.empty()) {
          const ssize_t n = copy_file_range(from, &at, to, nullptr, left, 0);
          if (n > 0 || (n < 0 && errno == EINTR)) {
            continue;
          }
          bytes.resize(1U << 18);
        }
        const ssize_t n = pread(from, bytes.data(), std::min<std::uint64_t>(bytes.size(), left), at);
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (n <= 0 || !writeAll(to, bytes.data(), static_cast<std::size_t>(n))) {
          return false;
        }
        at += n;
      }
      return true;
    }

    std::optional<std::uint64_t> sizeOf(int fd) {
      struct stat st{};
      return fstat(fd, &st) == 0 && S_ISREG(st.st_mode) ? std::optional(static_cast<std::uint64_t>(st.st_size)) : std::nullopt;
    }

    bool writeChange(int fd, const Sent& sent) {
      Record record{.msg = sent.msg, .payload = sent.payload.size()};
      if (sent.fd != nullptr) {
        const auto size = sizeOf(sent.fd->get());
        if (!size) {
          return false;
        }
        record.body = *size;
      }
      return writeAll(fd, &record, sizeof(record)) && writeAll(fd, sent.payload.data(), sent.payload.size()) &&
             (sent.fd == nullptr || copyAll(sent.fd->get(), fd, record.body));
    }

    // Up to the first one that is not whole: the Viewer ended while it was written.
    std::vector<Sent> readChanges(int fd, std::uint64_t left) {
      std::vector<Sent> out;
      Record record;
      while (left >= sizeof(record) && readAll(fd, &record, sizeof(record))) {
        left -= sizeof(record);
        const std::uint64_t body = record.body == kNone ? 0 : record.body;
        if (!preview::HelperClient::isChange(record.msg) || record.payload > preview::kMaxPayload || record.payload > left ||
            body > left - record.payload) {
          break;
        }
        Sent sent{.msg = record.msg, .payload = std::vector<std::uint8_t>(record.payload), .fd = nullptr};
        if (!readAll(fd, sent.payload.data(), sent.payload.size())) {
          break;
        }
        if (record.body != kNone) {
          std::vector<std::uint8_t> bytes(body);
          if (!readAll(fd, bytes.data(), bytes.size())) {
            break;
          }
          sent.fd = std::make_shared<preview::SharedFd>(annot::sealedMemfd(bytes));
        }
        left -= record.payload + body;
        out.push_back(std::move(sent));
      }
      return out;
    }

    std::optional<std::pair<Head, std::string>> readHead(int fd) {
      Head head;
      if (!readAll(fd, &head, sizeof(head)) || head.magic != kMagic || head.path > kMostPath) {
        return std::nullopt;
      }
      std::string path(head.path, '\0');
      return readAll(fd, path.data(), path.size()) ? std::optional(std::pair(head, std::move(path))) : std::nullopt;
    }

    // The folder, held until it is closed; -1 while another has it, or when it is not there.
    int hold(const std::filesystem::path& folder) {
      const int fd = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
      struct stat st{};
      if (fd >= 0 && (flock(fd, LOCK_EX | LOCK_NB) != 0 || fstat(fd, &st) != 0 || st.st_nlink == 0)) {
        close(fd);
        return -1;
      }
      return fd;
    }

    // The folder goes with its last file.
    void letGo(int fd, const std::filesystem::path& folder) {
      if (faccessat(fd, kChanges, F_OK, 0) != 0) {
        unlinkat(fd, kDocument, 0);
        unlinkat(fd, "changes.new", 0);
        unlinkat(fd, "document.new", 0);
        rmdir(folder.c_str());
      }
      close(fd);
    }
  } // namespace

  // Touched on the file-op thread alone.
  struct UnsavedChanges::Folder {
    std::filesystem::path path;
    int held = -1;
    int changes = -1; // open to add to
    bool document = false; // its copy is there
    bool failed = false;

    // A file of the folder that is there whole or not at all.
    bool put(const char* name, const char* part, const std::function<bool(int fd)>& fill, int* keep = nullptr) const {
      const int fd = openat(held, part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
      if (fd < 0) {
        return false;
      }
      const bool ok = fill(fd) && andromeda::syncPublishedPath(path / part) && renameat(held, part, held, name) == 0;
      if (!ok) {
        unlinkat(held, part, 0);
      }
      if (ok && keep != nullptr) {
        *keep = fd;
      } else {
        close(fd);
      }
      return ok;
    }

    void stopAdding() {
      if (changes >= 0) {
        close(std::exchange(changes, -1));
      }
    }

    bool keep(const State& state, int from, const std::vector<Sent>& more, bool all) {
      if (failed && !all) {
        return false; // what it adds to is not there
      }
      if (held < 0) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) {
          return false;
        }
        held = hold(path);
        if (held < 0) {
          return false;
        }
      }
      if (!document) {
        const auto size = sizeOf(from);
        document = size && put(kDocument, "document.new", [&](int fd) { return copyAll(from, fd, *size); });
        if (!document) {
          return false;
        }
      }
      const auto add = [&](int fd) { return std::ranges::all_of(more, [fd](const Sent& sent) { return writeChange(fd, sent); }); };
      if (!all && changes >= 0) {
        return add(changes) && andromeda::syncPublishedPath(path / kChanges);
      }
      stopAdding();
      return put(kChanges, "changes.new", [&](int fd) {
        Head head{.savedDepth = state.savedDepth ? *state.savedDepth : kNone, .path = state.path.size()};
        if (state.file) {
          head.hasFile = 1;
          head.device = state.file->device;
          head.inode = state.file->inode;
          head.size = state.file->size;
          head.mtimeNs = state.file->mtimeNs;
        }
        return writeAll(fd, &head, sizeof(head)) && writeAll(fd, state.path.data(), state.path.size()) && add(fd);
      }, &changes);
    }

    std::unique_ptr<Found> find() {
      if (held < 0) {
        held = hold(path);
      }
      if (held < 0) {
        return nullptr;
      }
      const preview::SharedFd fd(openat(held, kChanges, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
      const auto size = fd.get() >= 0 ? sizeOf(fd.get()) : std::nullopt;
      const auto head = size ? readHead(fd.get()) : std::nullopt;
      if (!head) {
        return nullptr;
      }
      auto found = std::make_unique<Found>();
      found->document = OpenedFile::open(path / kDocument);
      found->changes = readChanges(fd.get(), *size - sizeof(Head) - head->second.size());
      if (found->document == nullptr || found->changes.empty()) {
        return nullptr;
      }
      document = true;
      found->tried = head->first.tried != 0;
      found->state.path = head->second;
      if (head->first.savedDepth != kNone) {
        found->state.savedDepth = head->first.savedDepth;
      }
      if (head->first.hasFile != 0) {
        found->state.file = FileId{head->first.device, head->first.inode, head->first.size, head->first.mtimeNs};
      }
      return found;
    }

    void trying() const {
      const preview::SharedFd fd(openat(held, kChanges, O_WRONLY | O_CLOEXEC | O_NOFOLLOW));
      const std::uint64_t tried = 1;
      if (fd.get() < 0 || pwrite(fd.get(), &tried, sizeof(tried), offsetof(Head, tried)) != sizeof(tried) ||
          !andromeda::syncPublishedPath(path / kChanges)) {
        kLog.warn("cannot note that the changes are brought back");
      }
    }

    void forget() {
      stopAdding();
      if (held >= 0) {
        unlinkat(held, kChanges, 0);
      }
    }

    void release() {
      stopAdding();
      if (held >= 0) {
        letGo(std::exchange(held, -1), path);
      }
    }
  };

  UnsavedChanges::UnsavedChanges(std::filesystem::path folder) : m_folder(std::make_shared<Folder>()) { m_folder->path = std::move(folder); }

  UnsavedChanges::~UnsavedChanges() {
    andromeda::runFileOpAsync([folder = m_folder] {
      folder->release();
      return true;
    });
  }

  void UnsavedChanges::find(std::function<void(std::unique_ptr<Found> found)> done) {
    auto found = std::make_shared<std::unique_ptr<Found>>();
    andromeda::runFileOpAsync(
        [folder = m_folder, found] {
          *found = folder->find();
          return *found != nullptr;
        },
        [found, done = std::move(done)](bool) { done(std::move(*found)); });
  }

  void UnsavedChanges::trying() {
    andromeda::runFileOpAsync([folder = m_folder] {
      folder->trying();
      return true;
    });
  }

  void UnsavedChanges::keep(const State& state, int document, std::vector<Sent> changes, bool all) {
    // Its own fd: the document may be closed before this runs.
    auto from = std::make_shared<preview::SharedFd>(fcntl(document, F_DUPFD_CLOEXEC, 0));
    andromeda::runFileOpAsync([folder = m_folder, state, from, changes = std::move(changes), all] {
      const bool ok = folder->keep(state, from->get(), changes, all);
      if (!ok) {
        if (!folder->failed) {
          kLog.warn("the unsaved changes are not kept on disk");
        }
        if (all) {
          folder->forget(); // what is there is for an earlier state
        }
        folder->stopAdding();
      }
      folder->failed = !ok;
      return ok;
    });
  }

  void UnsavedChanges::forget() {
    andromeda::runFileOpAsync([folder = m_folder] {
      folder->forget();
      return true;
    });
  }

  std::vector<std::filesystem::path> UnsavedChanges::waiting(const std::filesystem::path& parent) {
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> found;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(parent, ec)) {
      const int held = hold(entry.path());
      if (held < 0) {
        continue;
      }
      const auto when = std::filesystem::last_write_time(entry.path() / kChanges, ec);
      const preview::SharedFd fd(openat(held, kChanges, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
      const auto head = fd.get() >= 0 && !ec ? readHead(fd.get()) : std::nullopt;
      const bool there = head && FileId::read(head->second).has_value();
      if (!head || (!there && std::filesystem::file_time_type::clock::now() - when > kMissingFor)) {
        unlinkat(held, kChanges, 0);
      } else if (there && head->first.tried == 0) {
        found.emplace_back(when, head->second);
      }
      letGo(held, entry.path());
    }
    std::ranges::sort(found);
    std::vector<std::filesystem::path> out;
    std::ranges::transform(found, std::back_inserter(out), [](const auto& one) { return one.second; });
    return out;
  }

  bool isVault(const std::string& mountinfo, const std::string& device) {
    // 36 35 98:0 /root /mount options [fields] - type source options
    std::istringstream lines(mountinfo);
    for (std::string line; std::getline(lines, line);) {
      std::istringstream words(line);
      std::string id;
      std::string parent;
      std::string dev;
      words >> id >> parent >> dev;
      const auto dash = line.find(" - ");
      if (dev != device || dash == std::string::npos) {
        continue;
      }
      const std::string type = line.substr(dash + 3, line.find(' ', dash + 3) - dash - 3);
      return std::ranges::any_of(std::array{"fuse.gocryptfs", "fuse.cryfs", "fuse.encfs", "fuse.securefs"},
                                 [&](const char* vault) { return type == vault; });
    }
    return false;
  }

  bool inVault(int fd) {
    struct stat st{};
    if (fstat(fd, &st) != 0) {
      return true;
    }
    std::ifstream in("/proc/self/mountinfo");
    return isVault({std::istreambuf_iterator<char>(in), {}}, std::format("{}:{}", major(st.st_dev), minor(st.st_dev)));
  }

} // namespace viewer
