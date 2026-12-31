#include "folder_sizes.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/sys/sys.h"
#include "ui/files/file_format.h"

#include <array>
#include <algorithm>
#include <set>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("folder-sizes");
  constexpr std::chrono::seconds kKeep{30};
  constexpr std::chrono::seconds kAtMost{20}; // per folder: a size that takes longer is not worth the disk time

  // Network and user-space file systems, where each folder read may cross a network, and the kernel's own ones.
  bool countable(const fs::path& folder) {
    static constexpr std::array<std::uint32_t, 13> kSkipped{
        0x6969U, 0xFF534D42U, 0xFE534D42U, 0x517BU, 0x65735546U, 0x01021997U, 0x5346414FU, 0x00C36400U, 0x47504653U,
        0x9FA0U, 0x62656572U, 0x0187U, 0x27E0EBU}; // nfs, cifs, smb2, smb, fuse, 9p, afs, ceph, gpfs, proc, sysfs, autofs, cgroup
    struct statfs info {};
    return ::statfs(folder.c_str(), &info) == 0 && !std::ranges::contains(kSkipped, static_cast<std::uint32_t>(info.f_type));
  }
} // namespace

FolderSizes::FolderSizes(std::function<void()> changed) : m_changed(std::move(changed)) {}

FolderSizes::~FolderSizes() {
  const std::lock_guard lock(m_queue->mutex);
  m_queue->folders.clear();
  *m_queue->stop = true;
}

std::string FolderSizes::text(const fs::path& folder, std::int64_t mtimeNs) {
  Known& known = m_known[folder];
  const bool fresh = known.at == std::chrono::steady_clock::time_point{};
  if (!fresh && (known.waiting || known.mtimeNs == mtimeNs)) {
    return known.bytes.has_value() ? formatFileSize(*known.bytes) : std::string();
  }
  known.waiting = true; // the old size stays on screen until the new one is there
  known.mtimeNs = mtimeNs;
  known.at = std::chrono::steady_clock::now();
  bool start = false;
  {
    const std::lock_guard lock(m_queue->mutex);
    m_queue->folders.push_back(folder);
    start = !std::exchange(m_queue->running, true);
  }
  if (start) {
    BlockingPool::instance().run([this, queue = m_queue, alive = std::weak_ptr<bool>(m_alive)] {
      while (true) {
        fs::path next;
        std::shared_ptr<std::atomic<bool>> stop;
        {
          const std::lock_guard lock(queue->mutex);
          if (queue->folders.empty()) {
            queue->running = false;
            return;
          }
          next = std::move(queue->folders.front());
          queue->folders.pop_front();
          stop = queue->stop;
        }
        const auto bytes = count(next, *stop, kAtMost);
        if (!*stop) {
          DeferredCall::callLater([this, alive, stop, next = std::move(next), bytes] {
            if (!alive.expired() && !*stop) {
              done(next, bytes);
            }
          });
        }
      }
    });
  }
  return known.bytes.has_value() ? formatFileSize(*known.bytes) : std::string();
}

void FolderSizes::done(const fs::path& folder, std::optional<std::uint64_t> bytes) {
  const auto it = m_known.find(folder);
  if (it == m_known.end()) {
    return;
  }
  Known& known = it->second;
  known.waiting = false;
  known.at = std::chrono::steady_clock::now();
  kLog.debug("size {} {}", folder.string(), bytes.has_value() ? std::to_string(*bytes) : std::string("unknown"));
  if (std::exchange(known.bytes, bytes) != bytes && m_changed) {
    m_changed();
  }
}

void FolderSizes::restart() {
  {
    const std::lock_guard lock(m_queue->mutex);
    m_queue->folders.clear();
    *std::exchange(m_queue->stop, std::make_shared<std::atomic<bool>>(false)) = true;
  }
  const auto now = std::chrono::steady_clock::now();
  std::erase_if(m_known, [&](const auto& entry) { return entry.second.waiting || now - entry.second.at > kKeep; });
}

std::optional<std::uint64_t> FolderSizes::count(const fs::path& folder, const std::atomic<bool>& stop,
                                                std::chrono::milliseconds atMost) {
  struct stat root {};
  // Network and FUSE folders are told by name, here and below: a hung one is never touched.
  if (!sys::remoteMount(folder.native()).empty() || !countable(folder) || ::stat(folder.c_str(), &root) != 0) {
    return std::nullopt;
  }
  const auto end = std::chrono::steady_clock::now() + atMost;
  std::uint64_t bytes = 0;
  std::set<std::pair<dev_t, ino_t>> linked;
  std::error_code ec;
  fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec);
  if (ec) {
    return std::nullopt;
  }
  for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec || stop || std::chrono::steady_clock::now() > end) {
      return std::nullopt;
    }
    std::error_code kind;
    if (!it->is_symlink(kind) && it->is_directory(kind) && !sys::remoteMount(it->path().native()).empty()) {
      it.disable_recursion_pending();
      continue;
    }
    struct stat st {};
    if (::lstat(it->path().c_str(), &st) != 0) {
      continue; // it went away meanwhile
    }
    if (S_ISDIR(st.st_mode) && st.st_dev != root.st_dev) {
      it.disable_recursion_pending();
    } else if (S_ISREG(st.st_mode) && (st.st_nlink < 2 || linked.emplace(st.st_dev, st.st_ino).second)) {
      bytes += static_cast<std::uint64_t>(st.st_size);
    }
  }
  return ec ? std::nullopt : std::optional(bytes);
}
