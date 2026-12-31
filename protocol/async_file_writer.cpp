#include "async_file_writer.h"
#include "log.h"
#include "os.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <format>
#include <fstream>
#include <random>
#include <mutex>
#include <set>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {

    constexpr Logger kLog("file-writer");

    // A whole-file write (path set) or an ordered operation (op set, path empty).
    struct Job {
      std::filesystem::path path;
      std::string text;
      WriteFn write;
      std::function<bool()> op;
      std::vector<WriteDone> dones;
    };

    constexpr std::string_view kTempTag = ".andro-";
    constexpr std::string_view kTempSuffix = ".tmp";
    // An unlocked temporary this old has no writer: the writer locks it right after it creates it.
    constexpr auto kDeadTemporaryAge = std::chrono::seconds(10);

    // UTF-8 on every OS; path::string() narrows through the Windows ANSI code page.
    std::string utf8(const std::filesystem::path& path) {
      const std::u8string text = path.u8string();
      return {text.begin(), text.end()};
    }

    // A temporary name is the producer's decimal pid, 16 hex digits and an optional counter.
    bool isWriterTemporary(std::string_view name) {
      if (!name.ends_with(kTempSuffix)) {
        return false;
      }
      name.remove_suffix(kTempSuffix.size());
      const auto tag = name.rfind(kTempTag);
      if (tag == std::string_view::npos || tag == 0) {
        return false;
      }
      auto identity = name.substr(tag + kTempTag.size());
      const auto digits = [](std::string_view value) {
        return !value.empty() && std::ranges::all_of(value, [](char c) { return c >= '0' && c <= '9'; });
      };
      const auto first = identity.find('-');
      if (first == std::string_view::npos || !digits(identity.substr(0, first))) {
        return false;
      }
      identity.remove_prefix(first + 1);
      const auto second = identity.find('-');
      const auto nonce = identity.substr(0, second);
      if (nonce.size() != 16 || !std::ranges::all_of(nonce, [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
          })) {
        return false;
      }
      return second == std::string_view::npos || digits(identity.substr(second + 1));
    }

    // Removes only recognized regular temporary files no writer holds.
    void sweepDeadTemporaries(const std::filesystem::path& dir) {
      std::error_code error;
      for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
        const std::string name = utf8(entry.path().filename());
        if (!isWriterTemporary(name)) {
          continue;
        }
        std::error_code ignored;
        if (entry.symlink_status(ignored).type() != std::filesystem::file_type::regular || ignored) {
          continue;
        }
        const auto written = std::filesystem::last_write_time(entry.path(), ignored);
        if (ignored || std::filesystem::file_time_type::clock::now() - written < kDeadTemporaryAge) {
          continue;
        }
        os::removeIfUnheld(entry.path());
      }
    }

    // Unique per process across PID namespaces: two sandboxes may both run as pid 2.
    const std::string& temporaryNonce() {
      static const auto* nonce = new std::string([] {
        std::random_device random;
        return std::format("{:08x}{:08x}", random(), random());
      }());
      return *nonce;
    }

    constexpr std::size_t kLongestName = 255; // bytes, the usual file systems' limit

    // Beside the target under its name, which is cut at a character boundary when the whole does not fit.
    std::filesystem::path temporaryFor(const std::filesystem::path& target) {
      static std::atomic<std::uint64_t> writes{0};
      // The pid is read per write: a forked child shares the random part and the count.
      const std::string tail = std::format(
          "{}{}-{}-{}{}", kTempTag, os::processId(), temporaryNonce(), writes.fetch_add(1), kTempSuffix
      );
      std::u8string name = target.filename().u8string();
      if (name.size() > kLongestName - tail.size()) {
        std::size_t keep = kLongestName - tail.size();
        while (keep > 0 && (name[keep] & 0xC0) == 0x80) {
          --keep;
        }
        name.resize(keep);
      }
      name.append(tail.begin(), tail.end());
      return target.parent_path() / name;
    }

    bool makeDirectories(const std::filesystem::path& dir, unsigned mode) {
      std::error_code error;
      if (dir.empty() || std::filesystem::is_directory(dir, error)) {
        return true;
      }
      // A missing root (an absent drive or share) is its own parent.
      if (dir == dir.parent_path()) {
        return false;
      }
      if (!makeDirectories(dir.parent_path(), mode)) {
        return false;
      }
      return os::makeDirectory(dir, mode);
    }

    class Writer {
    public:
      void post(Job job) {
        std::scoped_lock lock(m_mutex);
        if (!job.path.empty()) {
          // Ordered operations are barriers: a later write must not move ahead of one.
          for (auto it = m_queue.rbegin(); it != m_queue.rend(); ++it) {
            auto& pending = *it;
            if (pending.op) {
              break;
            }
            if (pending.path == job.path) {
              job.dones.insert(
                  job.dones.begin(), std::make_move_iterator(pending.dones.begin()),
                  std::make_move_iterator(pending.dones.end())
              );
              pending = std::move(job);
              return;
            }
          }
        }
        m_queue.push_back(std::move(job));
        if (!m_thread.joinable()) {
          m_thread = std::jthread([this](const std::stop_token& stop) { run(stop); });
        }
        m_wake.notify_one();
      }

      std::optional<std::string> pending(const std::filesystem::path& path) {
        std::scoped_lock lock(m_mutex);
        for (auto it = m_queue.rbegin(); it != m_queue.rend(); ++it) {
          if (!path.empty() && it->path == path) {
            return it->text;
          }
        }
        if (!path.empty() && m_running && m_running->path == path) {
          return m_running->text;
        }
        return std::nullopt;
      }

      void setPoster(MainLoopPoster poster) {
        std::scoped_lock lock(m_mutex);
        m_poster = std::move(poster);
      }

      [[nodiscard]] bool hasPoster() {
        std::scoped_lock lock(m_mutex);
        return static_cast<bool>(m_poster);
      }

      // Destroyed at exit: the stop request lets the queue drain, then the thread ends.
      ~Writer() {
        if (m_thread.joinable()) {
          m_thread.request_stop();
          m_wake.notify_one();
        }
      }

    private:
      void run(const std::stop_token& stop) {
        file_writer_platform::writerThreadStarted();
        std::unique_lock lock(m_mutex);
        while (true) {
          m_wake.wait(lock, stop, [this] { return !m_queue.empty(); });
          if (m_queue.empty()) {
            return;
          }
          m_running = std::move(m_queue.front());
          m_queue.pop_front();
          lock.unlock();
          bool ok = false;
          if (m_running->op) {
            ok = m_running->op();
          } else {
            ok = m_running->write ? m_running->write(m_running->path, m_running->text)
                                  : writeFileReplacing(m_running->path, m_running->text);
            if (!ok) {
              kLog.warn("cannot write {}", utf8(m_running->path));
            }
          }
          lock.lock();
          std::vector<WriteDone> dones = std::move(m_running->dones);
          m_running.reset();
          // The poster is cleared at teardown: its loop no longer runs a done.
          for (auto& done : dones) {
            if (m_poster) {
              m_poster([done = std::move(done), ok] { done(ok); });
            }
          }
        }
      }

      std::mutex m_mutex;
      std::condition_variable_any m_wake;
      std::deque<Job> m_queue;
      // The write in progress, until it lands; only the writer thread sets it, under m_mutex.
      std::optional<Job> m_running;
      MainLoopPoster m_poster;
      std::jthread m_thread; // last: joined before the queue goes away
    };

    Writer& writer() {
      static Writer instance;
      return instance;
    }

  } // namespace

  bool writeFileReplacing(
      const std::filesystem::path& path, std::string_view text, std::optional<unsigned> fileMode, unsigned dirMode,
      bool synced
  ) {
    return writeFileReplacing(path, {text}, ReplaceOptions{.fileMode = fileMode, .dirMode = dirMode, .synced = synced});
  }

  bool writeFileReplacing(
      const std::filesystem::path& path, std::initializer_list<std::string_view> parts,
      std::optional<unsigned> fileMode, unsigned dirMode, bool synced
  ) {
    return writeFileReplacing(path, parts, ReplaceOptions{.fileMode = fileMode, .dirMode = dirMode, .synced = synced});
  }

  bool writeFileReplacing(const std::filesystem::path& path, std::string_view text, const ReplaceOptions& options) {
    return writeFileReplacing(path, {text}, options);
  }

  bool writeFileReplacing(
      const std::filesystem::path& path, std::initializer_list<std::string_view> parts, const ReplaceOptions& options
  ) {
    const auto target = os::resolveTarget(path);
    if (!target) {
      return false;
    }
    noteBlockingWrite(*target);
    // Each directory is swept once per process; leaked, so a write that drains at exit never sees it destroyed.
    static auto* swept = new std::set<std::filesystem::path>;
    static auto* sweptMutex = new std::mutex;
    const std::filesystem::path dir = target->parent_path();
    if (!makeDirectories(dir, options.dirMode)) {
      return false;
    }
    if (const std::scoped_lock lock(*sweptMutex); swept->insert(dir).second) {
      sweepDeadTemporaries(dir);
    }
    return os::writeAndReplace(
        temporaryFor(*target), *target, parts, options.fileMode, options.synced, options.mayReplace
    );
  }

  std::optional<std::filesystem::path> resolveWriteTarget(const std::filesystem::path& path) {
    return os::resolveTarget(path);
  }

  namespace {

    // Gives the damaged file at `path` a second name, so replacing it loses nothing. False when it has none.
    bool keepDamaged(const std::filesystem::path& path) {
      const auto target = os::resolveTarget(path);
      if (!target) {
        return false;
      }
      std::error_code error;
      for (int number = 1;; ++number) {
        std::filesystem::path side = *target;
        side += number == 1 ? std::string(".broken") : std::format(".broken-{}", number);
        const auto there = std::filesystem::symlink_status(side, error).type();
        // An earlier try that could not write the new file left this name.
        if (there == std::filesystem::file_type::regular && std::filesystem::equivalent(*target, side, error)) {
          break;
        }
        if (there == std::filesystem::file_type::not_found) {
          std::filesystem::create_hard_link(*target, side, error);
          if (error == std::errc::file_exists) {
            continue;
          }
          if (error == std::errc::no_such_file_or_directory) {
            return true;
          }
          // Where there are no hard links the damaged file moves.
          if (error) {
            std::filesystem::rename(*target, side, error);
          }
          if (!error) {
            kLog.warn("{} was damaged; it is kept as {}", utf8(*target), utf8(side));
            break;
          }
        }
        if (there == std::filesystem::file_type::none || there == std::filesystem::file_type::not_found) {
          kLog.warn("cannot keep the damaged {} as {}: {}", utf8(*target), utf8(side), error.message());
          return false;
        }
      }
      return os::syncPath(target->parent_path());
    }

    bool isCopyName(std::u8string_view entry, std::u8string_view name) {
      if (!entry.starts_with(name)) {
        return false;
      }
      std::u8string_view tail = entry.substr(name.size());
      if (tail == u8".bad" || tail == u8".broken") {
        return true;
      }
      constexpr std::u8string_view kNumbered = u8".broken-";
      if (!tail.starts_with(kNumbered) || tail.size() == kNumbered.size()) {
        return false;
      }
      tail.remove_prefix(kNumbered.size());
      return std::ranges::all_of(tail, [](char8_t c) { return c >= u8'0' && c <= u8'9'; });
    }

    // The copies lie beside the file a link names; older versions left theirs beside the link.
    bool removeCopiesOf(const std::filesystem::path& path) {
      bool ok = true;
      std::vector<std::filesystem::path> names{path};
      if (const auto target = os::resolveTarget(path); target && *target != path) {
        names.push_back(*target);
      }
      for (const auto& file : names) {
        std::vector<std::filesystem::path> copies;
        std::error_code error;
        for (std::filesystem::directory_iterator it(file.parent_path(), error), end; !error && it != end;
             it.increment(error)) {
          if (isCopyName(it->path().filename().u8string(), file.filename().u8string())) {
            copies.push_back(it->path());
          }
        }
        if (error && error != std::errc::no_such_file_or_directory) {
          kLog.warn("cannot look for copies of {}: {}", utf8(file), error.message());
          ok = false;
        }
        for (const auto& copy : copies) {
          if (!std::filesystem::remove(copy, error) && error) {
            kLog.warn("cannot remove {}: {}", utf8(copy), error.message());
            ok = false;
          }
        }
        ok = (copies.empty() || os::syncPath(file.parent_path())) && ok;
      }
      return ok;
    }

  } // namespace

  struct StateFile::Shared {
    enum class Found { NotRead, Whole, Damaged, Unreadable };

    explicit Shared(std::filesystem::path file) : path(std::move(file)) {}

    const std::filesystem::path path;
    std::mutex writing; // one write or removal at a time, held across the disk
    std::mutex mutex;   // guards the two below and is never held across the disk, so no loop waits for a write
    Found found = Found::NotRead;
    std::uint64_t findings = 0; // of damage and read errors: one that arrives during a write outlasts it

    void set(Found next) {
      const std::scoped_lock lock(mutex);
      found = next;
    }

    void leave(std::string_view why) {
      {
        const std::scoped_lock lock(mutex);
        found = Found::Unreadable;
        ++findings;
      }
      // Once a path: some stores read their file again before each write.
      static auto* logged = new std::set<std::filesystem::path>;
      static auto* loggedMutex = new std::mutex;
      if (const std::scoped_lock lock(*loggedMutex); logged->insert(path).second) {
        kLog.warn("{}: {}; it is left as it is", utf8(path), why);
      }
    }

    // `read`: the caller has just read the file, so an earlier read error is over.
    void damaged(std::string_view why, bool read = false) {
      {
        const std::scoped_lock lock(mutex);
        if (found == Found::Unreadable && !read) {
          return;
        }
        found = Found::Damaged;
        ++findings;
      }
      kLog.warn("{}: {}; it is kept as .broken before a write in its place", utf8(path), why);
    }
  };

  StateFile::StateFile(std::filesystem::path path) : m_shared(std::make_shared<Shared>(std::move(path))) {}

  const std::filesystem::path& StateFile::path() const {
    static const std::filesystem::path none;
    return m_shared ? m_shared->path : none;
  }

  std::optional<std::string> StateFile::read(std::size_t maxBytes) const {
    if (!m_shared) {
      return std::nullopt;
    }
    std::error_code error;
    const auto type = std::filesystem::status(m_shared->path, error).type();
    if (type == std::filesystem::file_type::not_found) {
      m_shared->set(Shared::Found::Whole);
      return std::nullopt;
    }
    if (type == std::filesystem::file_type::regular) {
      std::ifstream in(m_shared->path, std::ios::binary);
      if (in) {
        std::string text;
        char buffer[16384];
        while (in.read(buffer, sizeof(buffer)) || in.gcount() > 0) {
          text.append(buffer, static_cast<std::size_t>(in.gcount()));
          if (text.size() > maxBytes) {
            m_shared->damaged("it is too long to be one", true);
            return std::nullopt;
          }
        }
        if (!in.bad()) {
          const std::scoped_lock lock(m_shared->mutex);
          // Damage found earlier stands until a write has kept the file: the caller has not judged these bytes yet.
          if (m_shared->found != Shared::Found::Damaged) {
            m_shared->found = Shared::Found::Whole;
          }
          return text;
        }
      }
    }
    m_shared->leave("it cannot be read");
    return std::nullopt;
  }

  void StateFile::damaged(std::string_view why) const {
    if (m_shared) {
      m_shared->damaged(why);
    }
  }

  bool StateFile::whole() const {
    if (!m_shared) {
      return false;
    }
    const std::scoped_lock lock(m_shared->mutex);
    return m_shared->found == Shared::Found::Whole;
  }

  bool StateFile::unreadable() const {
    if (!m_shared) {
      return false;
    }
    const std::scoped_lock lock(m_shared->mutex);
    return m_shared->found == Shared::Found::Unreadable;
  }

  void StateFile::removeCopies() const {
    if (!m_shared) {
      return;
    }
    {
      const std::scoped_lock lock(m_shared->mutex);
      if (m_shared->found == Shared::Found::Damaged) {
        m_shared->found = Shared::Found::Whole;
      }
    }
    runFileOpAsync([shared = m_shared] {
      const std::scoped_lock writing(shared->writing);
      return removeCopiesOf(shared->path);
    });
  }

  bool StateFile::write(const std::function<bool()>& replace) const {
    if (!m_shared) {
      return false;
    }
    const std::scoped_lock writing(m_shared->writing);
    Shared::Found found{};
    std::uint64_t findings = 0;
    {
      const std::scoped_lock lock(m_shared->mutex);
      found = m_shared->found;
      findings = m_shared->findings;
    }
    switch (found) {
    case Shared::Found::Unreadable:
      return false;
    case Shared::Found::NotRead: {
      std::error_code error;
      if (std::filesystem::status(m_shared->path, error).type() != std::filesystem::file_type::not_found) {
        kLog.warn("{} was not read; it is left as it is", utf8(m_shared->path));
        return false;
      }
      break;
    }
    case Shared::Found::Damaged:
      if (!keepDamaged(m_shared->path)) {
        return false;
      }
      break;
    case Shared::Found::Whole:
      break;
    }
    if (!replace()) {
      return false;
    }
    const std::scoped_lock lock(m_shared->mutex);
    if (m_shared->findings == findings) {
      m_shared->found = Shared::Found::Whole;
    }
    return true;
  }

  bool StateFile::write(std::string_view text, const ReplaceOptions& options) const {
    return write([&] { return writeFileReplacing(path(), text, options); });
  }

  void StateFile::writeAsync(std::string text, ReplaceOptions options, WriteDone done) const {
    // Nothing to queue: the writer would report a failed write each time.
    if (unreadable()) {
      if (done) {
        runFileOpAsync([] { return false; }, std::move(done));
      }
      return;
    }
    writeFileAsync(
        path(), std::move(text),
        [file = *this, options = std::move(options)](const std::filesystem::path&, const std::string& contents) {
          return file.write(contents, options);
        },
        std::move(done)
    );
  }

  bool exchangeExistingFiles(const std::filesystem::path& staged, const std::filesystem::path& destination) {
    noteBlockingWrite(destination);
    return staged.parent_path() == destination.parent_path() && staged != destination &&
           os::exchangeExisting(staged, destination);
  }

  bool syncPublishedPath(const std::filesystem::path& path) {
    noteBlockingWrite(path);
    return os::syncPath(path);
  }

  std::error_code writeKernelAttribute(const std::filesystem::path& path, std::string_view value) {
    return os::writeExisting(path, value);
  }

  namespace {
    thread_local bool t_loopRunning = false;
    std::atomic<std::uint64_t> g_blockingLoopWrites{0};
  } // namespace

  LoopThreadScope::LoopThreadScope() noexcept { t_loopRunning = true; }
  LoopThreadScope::~LoopThreadScope() { t_loopRunning = false; }

  void noteBlockingWrite(const std::filesystem::path& path) {
    if (!t_loopRunning) {
      return;
    }
    if (file_writer_platform::inMemory(path)) {
      return;
    }
    g_blockingLoopWrites.fetch_add(1, std::memory_order_relaxed);
    static auto* logged = new std::set<std::filesystem::path>;
    static auto* loggedMutex = new std::mutex;
    if (const std::scoped_lock lock(*loggedMutex); logged->insert(path).second) {
      kLog.warn("blocking write on the main loop: {}", utf8(path));
    }
  }

  std::uint64_t blockingLoopWrites() noexcept { return g_blockingLoopWrites.load(std::memory_order_relaxed); }

  void setFileWriteDonePoster(MainLoopPoster poster) { writer().setPoster(std::move(poster)); }

  namespace {
    std::vector<WriteDone> doneList(WriteDone done) {
      std::vector<WriteDone> dones;
      if (done) {
        if (!writer().hasPoster()) {
          kLog.error("a file write has a completion but this process set no main-loop poster; dropping it");
          return dones;
        }
        dones.push_back(std::move(done));
      }
      return dones;
    }
  } // namespace

  void writeFileAsync(std::filesystem::path path, std::string text, WriteFn write, WriteDone done) {
    writer().post({std::move(path), std::move(text), std::move(write), {}, doneList(std::move(done))});
  }

  void runFileOpAsync(std::function<bool()> op, WriteDone done) {
    writer().post({{}, {}, {}, std::move(op), doneList(std::move(done))});
  }

  std::optional<std::string> pendingFileText(const std::filesystem::path& path) { return writer().pending(path); }

  bool writeSynced(const std::filesystem::path& path, const std::string& text) {
    return writeFileReplacing(path, text, {.synced = true});
  }

} // namespace andromeda
