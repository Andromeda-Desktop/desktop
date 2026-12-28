#include "notes/notes_service.h"

#include "core/deferred_call.h"
#include "core/files/directory_watcher.h"
#include "core/log.h"
#include "notes/folder.h"
#include "protocols/heap.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <map>
#include <poll.h>
#include <set>
#include <system_error>
#include <utility>

namespace {

  constexpr Logger kLog("notes");

  // The watched folders of one run of the worker, and what their events left to read.
  class Watch {
  public:
    explicit Watch(std::filesystem::path root) : m_root(std::move(root)) {}

    DirectoryWatcher& watcher() { return m_watcher; }

    // Watches the folders there are now.
    void folders(const std::vector<std::filesystem::path>& folders) {
      std::erase_if(m_watched, [&](const auto& watched) {
        if (watched.first.empty() || std::ranges::contains(folders, watched.first)) {
          return false;
        }
        m_watcher.unwatch(watched.second);
        return true;
      });
      add({}, DirectoryWatcher::Follow::Path);
      for (const std::filesystem::path& folder : folders) {
        add(folder, DirectoryWatcher::Follow::Inode);
      }
    }

    [[nodiscard]] bool takeRescan() { return std::exchange(m_rescan, false); }
    [[nodiscard]] std::set<std::filesystem::path> takeTouched() { return std::exchange(m_touched, {}); }

  private:
    void add(const std::filesystem::path& folder, DirectoryWatcher::Follow follow) {
      if (m_watched.contains(folder)) {
        return;
      }
      const auto id = m_watcher.watch(
          folder.empty() ? m_root : m_root / folder,
          [this, folder](DirectoryWatcher::Event event, const std::string& name, const std::string& newName) {
            seen(folder, event, name, newName);
          },
          follow
      );
      if (id >= 0) {
        m_watched.emplace(folder, id);
      }
    }

    void seen(
        const std::filesystem::path& folder, DirectoryWatcher::Event event, const std::string& name,
        const std::string& newName
    ) {
      using Event = DirectoryWatcher::Event;
      if (event == Event::Gone) {
        m_watched.erase(folder);
        m_rescan = true;
        return;
      }
      if (event == Event::Overflow) {
        m_rescan = true;
        return;
      }
      if (event == Event::Changed) {
        return;
      }
      for (const std::string* one : {&name, &newName}) {
        if (desk::notes::isNoteName(*one)) {
          m_touched.insert(folder / *one);
        } else if (!one->empty() && (!one->starts_with('.') || *one == desk::notes::kDeletedFolder)) {
          // A folder that came, or one that was watched and went.
          std::error_code error;
          if (m_watched.contains(folder / *one) || std::filesystem::is_directory(m_root / folder / *one, error)) {
            m_rescan = true;
          }
        }
      }
    }

    std::filesystem::path m_root;
    DirectoryWatcher m_watcher;
    std::map<std::filesystem::path, DirectoryWatcher::WatchId> m_watched;
    std::set<std::filesystem::path> m_touched;
    bool m_rescan = false;
  };

} // namespace

NotesService::NotesService(std::filesystem::path folder) : m_folder(std::move(folder)) {}

NotesService::~NotesService() { halt(); }

std::uint64_t NotesService::addChangeCallback(Changed callback) {
  m_callbacks.emplace(m_nextCallback, std::move(callback));
  return m_nextCallback++;
}

void NotesService::removeChangeCallback(std::uint64_t id) { m_callbacks.erase(id); }

void NotesService::start() {
  ++m_users;
  if (running() || !m_wake.valid()) {
    return;
  }
  m_stop = false;
  m_thread = std::thread([this] { work(); });
}

void NotesService::stop() {
  if (m_users > 0 && --m_users == 0) {
    halt();
  }
}

void NotesService::halt() {
  if (!running()) {
    return;
  }
  m_stop = true;
  if (!m_wake.signal()) {
    kLog.warn("could not wake the notes worker: {}", std::system_category().message(errno));
  }
  m_thread.join();
  const std::scoped_lock lock(m_mutex);
  m_tasks.clear();
  m_alive = std::make_shared<int>(0);
}

void NotesService::run(Job job, std::function<void()> reply) {
  if (!running()) {
    return;
  }
  {
    const std::scoped_lock lock(m_mutex);
    m_tasks.push_back({std::move(job), std::move(reply)});
  }
  if (!m_wake.signal()) {
    kLog.warn("could not wake the notes worker: {}", std::system_category().message(errno));
  }
}

void NotesService::rows(std::function<void(std::vector<desk::notes::Row>)> reply) {
  ask<std::vector<desk::notes::Row>>(
      [](desk::notes::Index& index, desk::notes::Store&) { return index.rows(); }, std::move(reply)
  );
}

void NotesService::keyPoints(
    std::filesystem::path note, std::function<void(std::vector<desk::notes::ListedLine>)> reply
) {
  ask<std::vector<desk::notes::ListedLine>>(
      [note = std::move(note)](desk::notes::Index& index, desk::notes::Store&) { return index.keyPoints(note); },
      std::move(reply)
  );
}

void NotesService::captureTargets(
    std::chrono::year_month_day day, std::function<void(desk::notes::CaptureTargets)> reply
) {
  ask<desk::notes::CaptureTargets>(
      [day](desk::notes::Index& index, desk::notes::Store&) { return index.captureTargets(day); }, std::move(reply)
  );
}

void NotesService::capture(desk::notes::Capture what, std::function<void(Captured)> reply) {
  start();
  if (!running()) {
    stop();
    reply(std::unexpected(desk::notes::Failure::Io));
    return;
  }
  ask<Captured>(
      [what = std::move(what)](desk::notes::Index& index, desk::notes::Store& store) {
        return desk::notes::capture(index, store, what);
      },
      [this, reply = std::move(reply)](Captured written) {
        reply(std::move(written));
        stop();
      }
  );
}

void NotesService::post(std::function<void()> fn) { DeferredCall::callLaterIfAlive(m_alive, std::move(fn)); }

void NotesService::work() {
  sys::setCurrentThreadName("notes");
  desk::notes::Index index(m_folder, {}, desk::notes::Index::Holds::Marks);
  desk::notes::Store store(m_folder, [&index](const std::filesystem::path& note, std::string_view id) {
    return index.isCopy(note, id);
  });
  Watch watch(m_folder);

  const auto announce = [this](std::vector<desk::notes::TimedLine> appeared) {
    post([this, appeared = std::move(appeared)] {
      const std::uint64_t end = m_nextCallback;
      for (auto it = m_callbacks.begin(); it != m_callbacks.end() && it->first < end;) {
        const std::uint64_t id = it->first;
        // A copy: the callback may remove itself.
        const Changed callback = it->second;
        callback(appeared);
        it = m_callbacks.upper_bound(id);
      }
    });
  };
  const auto rescan = [&](std::vector<desk::notes::TimedLine>* appeared) {
    // Watched before it is listed, so that nothing written meanwhile is missed.
    watch.folders(desk::notes::noteFolders(m_folder));
    return index.refresh(m_stop, {}, appeared);
  };
  const auto since = [](std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  };
  const auto apply = [&] {
    std::vector<desk::notes::TimedLine> appeared;
    bool changed = false;
    const auto start = std::chrono::steady_clock::now();
    const std::set<std::filesystem::path> touched = watch.takeTouched();
    if (watch.takeRescan()) {
      changed = rescan(&appeared);
    }
    for (const std::filesystem::path& note : touched) {
      changed = index.update(note, &appeared) || changed;
    }
    if (changed) {
      kLog.debug("read {} changed notes in {:.2f} ms", touched.size(), since(start));
      announce(std::move(appeared));
    }
  };

  // What is there at the start did not appear: it may well have been set in time.
  const auto start = std::chrono::steady_clock::now();
  (void)rescan(nullptr);
  // The first read leaves megabytes of freed note text behind in the allocator.
  (void)heap::releaseFree();
  kLog.debug("first read of the notes took {:.0f} ms", since(start));
  announce({});

  while (!m_stop) {
    std::vector<pollfd> fds{{.fd = m_wake.pollFd(), .events = POLLIN, .revents = 0}};
    const std::size_t at = watch.watcher().addPollFds(fds);
    if (::poll(fds.data(), fds.size(), watch.watcher().pollTimeoutMs()) < 0 && errno != EINTR) {
      kLog.warn("the notes worker stopped: {}", std::system_category().message(errno));
      return;
    }
    m_wake.drain();
    watch.watcher().dispatch(fds, at);
    apply();
    while (!m_stop) {
      Task task;
      {
        const std::scoped_lock lock(m_mutex);
        if (m_tasks.empty()) {
          break;
        }
        task = std::move(m_tasks.front());
        m_tasks.pop_front();
      }
      watch.watcher().processEvents();
      apply();
      task.job(index, store);
      if (task.reply) {
        post(std::move(task.reply));
      }
    }
  }
}
