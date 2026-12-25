#include "app/state_store.h"

#include "core/log.h"
#include "core/sys/sys.h"
#include "protocols/backoff.h"
#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>
#include <unistd.h>

namespace {
  constexpr Logger kLog("app-state");
  constexpr auto kSaveDelay = std::chrono::milliseconds(500);

  bool writeAll(int fd, const std::string& text) {
    std::size_t done = 0;
    while (done < text.size()) {
      const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        return false;
      }
      done += static_cast<std::size_t>(n);
    }
    return true;
  }

  bool writeFile(const std::filesystem::path& file, const std::string& text) {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const std::string tmp = file.string() + ".tmp";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
      kLog.warn("cannot write {}: {}", tmp, std::strerror(errno));
      return false;
    }
    const bool ok = writeAll(fd, text) && ::fsync(fd) == 0;
    ::close(fd);
    if (!ok || ::rename(tmp.c_str(), file.c_str()) != 0) {
      kLog.warn("cannot save {}: {}", file.string(), std::strerror(errno));
      ::unlink(tmp.c_str());
      return false;
    }
    return true;
  }
} // namespace

// One thread that writes the newest text handed to it. Copies are numbered: a copy is attempted once it is the
// newest, and a newer one replaces it while it waits or retries.
class StateStore::Writer {
public:
  explicit Writer(std::filesystem::path file) : m_file(std::move(file)) {}

  // Attempts the waiting copy once more, then stops.
  ~Writer() {
    {
      const std::scoped_lock lock(m_mutex);
      m_stop = true;
    }
    m_wake.notify_one();
    if (m_thread.joinable()) {
      m_thread.join();
    }
  }

  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;

  std::uint64_t submit(std::string text) {
    std::uint64_t copy = 0;
    {
      const std::scoped_lock lock(m_mutex);
      m_text = std::move(text);
      copy = ++m_submitted;
      if (!m_thread.joinable()) {
        m_thread = std::thread([this] { run(); });
      }
    }
    m_wake.notify_one();
    return copy;
  }

  // Waits for the attempt at `copy` or a newer one; true when one of them reached the disk.
  bool waitFor(std::uint64_t copy) {
    std::unique_lock lock(m_mutex);
    m_attemptDone.wait(lock, [&] { return m_attempted >= copy; });
    return m_written >= copy;
  }

  [[nodiscard]] bool pending() const {
    const std::scoped_lock lock(m_mutex);
    return m_text.has_value();
  }

private:
  void run() {
    sys::setCurrentThreadName("state-save");
    std::unique_lock lock(m_mutex);
    while (true) {
      m_wake.wait(lock, [&] { return m_stop || m_text.has_value(); });
      if (!m_text.has_value()) {
        return;
      }
      const std::string text = *m_text;
      const std::uint64_t copy = m_submitted;
      lock.unlock();
      const bool ok = writeFile(m_file, text);
      lock.lock();
      m_attempted = copy;
      if (ok) {
        m_written = copy;
        m_retry.reset();
        if (m_submitted == copy) {
          m_text.reset();
        }
      }
      m_attemptDone.notify_all();
      if (!ok) {
        if (m_stop) {
          return;
        }
        m_wake.wait_for(lock, m_retry.nextDelay(), [&] { return m_stop || m_submitted != copy; });
      }
    }
  }

  const std::filesystem::path m_file;
  mutable std::mutex m_mutex;
  std::condition_variable m_wake;
  std::condition_variable m_attemptDone;
  std::optional<std::string> m_text;
  std::uint64_t m_submitted = 0;
  std::uint64_t m_attempted = 0;
  std::uint64_t m_written = 0;
  retry::Backoff m_retry{std::chrono::seconds(1), std::chrono::seconds(60)};
  bool m_stop = false;
  std::thread m_thread;
};

StateStore::StateStore(std::filesystem::path file) : m_file(std::move(file)) {}

StateStore::~StateStore() {
  if (dirty()) {
    flush();
  }
}

StateStore::Writer& StateStore::writer() {
  if (m_writer == nullptr) {
    m_writer = std::make_unique<Writer>(m_file);
  }
  return *m_writer;
}

std::filesystem::path StateStore::pathFor(std::string_view appId) {
  const std::string state = xdg::stateHome();
  const std::filesystem::path base = state.empty() ? std::filesystem::path("/tmp") : std::filesystem::path(state);
  return base / "andromeda" / std::string(appId) / "state.json";
}

void StateStore::load() {
  m_data = nlohmann::json::object();
  std::ifstream in(m_file);
  if (!in) {
    return;
  }
  try {
    nlohmann::json parsed = nlohmann::json::parse(in);
    if (parsed.is_object()) {
      m_data = std::move(parsed);
      return;
    }
  } catch (const nlohmann::json::exception& e) {
    kLog.warn("{} is not valid JSON ({}); starting with empty state", m_file.string(), e.what());
  }
  std::error_code ec;
  std::filesystem::rename(m_file, m_file.string() + ".bad", ec);
}

void StateStore::set(std::string_view pointer, nlohmann::json value) {
  const nlohmann::json::json_pointer ptr{std::string(pointer)};
  if (m_data.contains(ptr) && m_data.at(ptr) == value) {
    return;
  }
  m_data[ptr] = std::move(value);
  m_dirty = true;
  m_saveTimer.start(kSaveDelay, [this] { save(); });
}

void StateStore::erase(std::string_view pointer) {
  const nlohmann::json::json_pointer ptr{std::string(pointer)};
  if (ptr.empty() || !m_data.contains(ptr)) {
    return;
  }
  m_data.at(ptr.parent_pointer()).erase(ptr.back());
  m_dirty = true;
  m_saveTimer.start(kSaveDelay, [this] { save(); });
}

void StateStore::save() {
  m_saveTimer.stop();
  if (!m_dirty) {
    return;
  }
  m_dirty = false;
  writer().submit(m_data.dump(2) + "\n");
}

bool StateStore::flush() {
  m_saveTimer.stop();
  if (!dirty()) {
    return true;
  }
  m_dirty = false;
  Writer& w = writer();
  return w.waitFor(w.submit(m_data.dump(2) + "\n"));
}

bool StateStore::dirty() const { return m_dirty || (m_writer != nullptr && m_writer->pending()); }
