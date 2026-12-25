#include "shell/desktop/desktop_file_ops.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/session_bus.h"
#include "dbus/reply_log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>
#include <sdbus-c++/sdbus-c++.h>

namespace {
  constexpr Logger kLog("desktop-icons");
  const sdbus::ServiceName kName{"org.andromeda.FileOps1"};
  const sdbus::ObjectPath kPath{"/org/andromeda/FileOps1"};
  constexpr auto kInterface = "org.andromeda.FileOps1";
  constexpr auto kJobInterface = "org.andromeda.FileOps1.Job";
  constexpr auto kProperties = "org.freedesktop.DBus.Properties";
  constexpr std::size_t kUndoDepth = 50;
  // A job shorter than this never shows progress, so a quick copy does not flash the island.
  constexpr auto kShowAfter = std::chrono::milliseconds(800);

  using Bytes = std::vector<std::uint8_t>;
  using Properties = std::map<std::string, sdbus::Variant>;

  Bytes bytes(const std::filesystem::path& path) {
    const std::string& s = path.native();
    return {s.begin(), s.end()};
  }

  bool finished(const std::string& state) { return state == "done" || state == "failed" || state == "cancelled"; }

  // By Kind: the method that starts the job.
  constexpr std::array<const char*, 8> kMethods{"Copy", "Move",    "Trash",   "Delete",
                                                "Undo", "Restore", "Extract", "Compress"};
  // By Kind: the name in the job's Kind property. The others (tags, checksums, a storage scan) show in their own window.
  constexpr std::array<std::string_view, 8> kKinds{"copy", "move",    "trash",   "delete",
                                                   "undo", "restore", "extract", "compress"};

  const char* methodOf(DesktopFileOps::Kind kind) { return kMethods[static_cast<std::size_t>(kind)]; }

  std::optional<DesktopFileOps::Kind> kindOf(const std::string& name) {
    const auto it = std::ranges::find(kKinds, name);
    return it == kKinds.end() ? std::nullopt : std::optional{static_cast<DesktopFileOps::Kind>(it - kKinds.begin())};
  }

  std::filesystem::path pathFrom(const Bytes& name) { return std::string(name.begin(), name.end()); }
} // namespace

DesktopFileOps::DesktopFileOps(SessionBus* bus) : m_bus(bus) {
  if (m_bus != nullptr) {
    m_manager = sdbus::createProxy(m_bus->connection(), kName, kPath);
    m_manager->uponSignal("PropertiesChanged")
        .onInterface(kProperties)
        .call([this](const std::string& iface, const Properties& changed, const std::vector<std::string>&) {
          if (const auto jobs = changed.find("Jobs"); iface == kInterface && jobs != changed.end()) {
            const auto paths = jobs->second.get<std::vector<sdbus::ObjectPath>>();
            followJobs({paths.begin(), paths.end()});
          }
        });
    m_ownerWatch = NameOwnerWatch::name(m_bus->connection(), std::string(kName),
        [this](const std::string&, const std::string& oldOwner, const std::string& newOwner) {
          if (!oldOwner.empty() && oldOwner != newOwner) ownerLost(); // first activation is not loss/replacement
          if (!newOwner.empty()) readJobs(); // only a running daemon is asked: the call would start it
        });
  }
}

DesktopFileOps::~DesktopFileOps() = default;

void DesktopFileOps::ownerLost() {
  m_ownerEpoch.advance();
  auto starts = std::exchange(m_pendingReceipts, {});
  auto jobs = std::exchange(m_jobs, {});
  m_undo.clear();
  m_known.clear();
  for (auto& [_, complete] : starts) complete(false);
  for (auto& [_, job] : jobs) {
    if (job.done) job.done(false);
  }
  progressChanged();
}

void DesktopFileOps::readJobs() {
  m_manager->getPropertyAsync("Jobs")
      .onInterface(kInterface)
      .uponReplyInvoke([this, alive = std::weak_ptr<bool>(m_alive), generation = m_ownerEpoch.ticket()](
                           std::optional<sdbus::Error> error, sdbus::Variant value) {
        if (alive.expired() || !m_ownerEpoch.current(generation) || error.has_value()) {
          return;
        }
        const auto paths = value.get<std::vector<sdbus::ObjectPath>>();
        followJobs({paths.begin(), paths.end()});
      });
}

void DesktopFileOps::followJobs(const std::vector<std::string>& paths) {
  std::set<std::string> listed(paths.begin(), paths.end());
  for (const std::string& path : listed) {
    if (!m_known.contains(path) && !m_jobs.contains(path)) {
      track(path, std::nullopt, 0);
      m_jobs.at(path).own = false;
    }
  }
  m_known = std::move(listed);
}

bool DesktopFileOps::transfer(bool move, const std::vector<std::filesystem::path>& sources,
                              const std::filesystem::path& destination, Done done) {
  return start(move ? Kind::Move : Kind::Copy, sources, destination, std::move(done));
}

bool DesktopFileOps::trash(const std::vector<std::filesystem::path>& paths, Done done) {
  return start(Kind::Trash, paths, std::nullopt, std::move(done));
}

bool DesktopFileOps::remove(const std::vector<std::filesystem::path>& paths) {
  return start(Kind::Delete, paths, std::nullopt);
}

bool DesktopFileOps::start(Kind kind, const std::vector<std::filesystem::path>& sources,
                           const std::optional<std::filesystem::path>& destination, Done done) {
  if (m_manager == nullptr || sources.empty()) {
    return false;
  }
  std::vector<Bytes> list;
  for (const auto& source : sources) {
    list.push_back(bytes(source));
  }
  const auto startId = ++m_nextStart;
  if (done) m_pendingReceipts.emplace(startId, std::move(done));
  const auto reply = [this, alive = std::weak_ptr<bool>(m_alive), kind,
                      count = sources.size(), startId, generation = m_ownerEpoch.ticket()](std::optional<sdbus::Error> error, sdbus::ObjectPath job) {
    if (alive.expired() || !m_ownerEpoch.current(generation)) {
      return;
    }
    auto pending = m_pendingReceipts.extract(startId);
    auto completion = pending.empty() ? Done{} : std::move(pending.mapped());
    if (error.has_value()) {
      if (completion) completion(false);
      kLog.warn("FileOps1 {} failed: {}", methodOf(kind), error->getMessage());
      if (m_onError) {
        m_onError(kind, error->getMessage());
      }
      return;
    }
    kLog.debug("desktop {} of {} items as {}", methodOf(kind), count, std::string(job));
    track(job, kind, count, std::move(completion));
  };
  try {
    auto call = m_manager->callMethodAsync(methodOf(kind)).onInterface(kInterface);
    if (destination.has_value()) {
      call.withArguments(list, bytes(*destination)).uponReplyInvoke(reply);
    } else {
      call.withArguments(list).uponReplyInvoke(reply);
    }
  } catch (const sdbus::Error& e) {
    m_pendingReceipts.erase(startId);
    kLog.warn("FileOps1 is not reachable: {}", e.getMessage());
    return false;
  }
  return true;
}

// A job started here replaces its own entry from the daemon's list, which can come before the reply.
void DesktopFileOps::track(const std::string& path, std::optional<Kind> kind, std::size_t items, Done done) {
  const auto generation = m_ownerEpoch.ticket();
  auto proxy = sdbus::createProxy(m_bus->connection(), kName, sdbus::ObjectPath{path});
  proxy->uponSignal("PropertiesChanged")
      .onInterface(kProperties)
      .call([this, path, generation](const std::string& iface, const Properties& changed, const std::vector<std::string>&) {
        if (m_ownerEpoch.current(generation) && iface == kJobInterface) {
          apply(path, changed);
        }
      });
  auto* raw = proxy.get();
  Job& job = m_jobs[path] = Job{.proxy = std::move(proxy), .ticket = m_jobTickets.begin(),.kind = kind, .items = items,
                                .started = std::chrono::steady_clock::now(), .done = std::move(done)};
  job.reveal.start(kShowAfter, [this] { progressChanged(); });
  // The job may have asked or finished before the signal was wired: read its state once.
  raw->callMethodAsync("GetAll")
      .onInterface(kProperties)
      .withArguments(std::string(kJobInterface))
      .uponReplyInvoke([this, alive = std::weak_ptr<bool>(m_alive), path, generation](std::optional<sdbus::Error> error,
                                                                           Properties all) {
        if (alive.expired() || !m_ownerEpoch.current(generation) || !m_jobs.contains(path)) {
          return;
        }
        if (error.has_value()) {
          if (auto completion = std::move(m_jobs.at(path).done)) completion(false);
          m_jobs.erase(path); // gone already (daemon restart): nothing to follow
          progressChanged();
          return;
        }
        apply(path, all);
      });
}

void DesktopFileOps::apply(const std::string& path, const Properties& changed) {
  const auto it = m_jobs.find(path);
  if (it == m_jobs.end() || it->second.phase != Phase::Running) {
    return;
  }
  Job& job = it->second;
  const auto read = [&](const char* name, auto& out) {
    if (const auto value = changed.find(name); value != changed.end()) {
      out = value->second.get<std::remove_reference_t<decltype(out)>>();
    }
  };
  read("DoneBytes", job.doneBytes);
  read("TotalBytes", job.totalBytes);
  read("DoneFiles", job.doneFiles);
  read("TotalFiles", job.totalFiles);
  read("Error", job.error);
  if (const auto current = changed.find("Current"); current != changed.end()) {
    job.current = pathFrom(current->second.get<Bytes>()).filename().string();
  }
  if (const auto conflict = changed.find("Conflict"); conflict != changed.end()) {
    const auto pair = conflict->second.get<sdbus::Struct<Bytes, Bytes>>();
    job.asked = pathFrom(std::get<0>(pair)).filename().string();
  }
  if (const auto destination = changed.find("Destination"); destination != changed.end()) {
    job.destination = pathFrom(destination->second.get<Bytes>());
  }
  if (const auto kind = changed.find("Kind"); !job.own && kind != changed.end()) {
    job.kind = kindOf(kind->second.get<std::string>());
  }
  const auto state = changed.find("State");
  if (state == changed.end()) {
    progressChanged();
    return;
  }
  const auto value = state->second.get<std::string>();
  job.state = value == "paused" ? State::Paused : value == "conflict" && !job.own ? State::Asks : State::Runs;
  if (value == "conflict" && job.own) {
    // No conflict sheet in the shell: keep both, as Finder names a dropped clash "name 2".
    job.proxy->callMethodAsync("ResolveConflict")
        .onInterface(kJobInterface)
        .withArguments(std::string("keep_both"), true)
        .uponReplyInvoke(logReply(kLog, "ResolveConflict"));
  } else if (finished(value)) {
    const auto undoable = changed.find("Undoable");
    finish(path, value, undoable != changed.end() && undoable->second.get<bool>());
    return;
  }
  progressChanged();
}

void DesktopFileOps::finish(const std::string& path, const std::string& state, bool undoable) {
  Job& job = m_jobs.at(path);
  job.phase = Phase::Finishing; // the signal and the first GetAll can both report the end
  if (auto completion = std::move(job.done)) completion(state == "done");
  if (state == "failed" && job.own) {
    kLog.warn("desktop {} job {} failed: {}", methodOf(*job.kind), path, job.error);
    if (m_onError) {
      m_onError(*job.kind, job.error);
    }
  }
  progressChanged();
  const bool remember = job.own && state == "done" && job.kind != Kind::Delete && job.kind != Kind::Undo;
  // The daemon signals State before Undoable: read Undoable once more when it was not in the same signal.
  const auto settle = [this, path, ticket = job.ticket, generation = m_ownerEpoch.ticket()](bool canUndo) {
    if (!m_ownerEpoch.current(generation)) return;
    kLog.debug("desktop job {} finished, undoable {}", path, canUndo);
    if (canUndo) {
      m_undo.push_back(path);
      if (m_undo.size() > kUndoDepth) {
        m_undo.erase(m_undo.begin());
      }
    }
    // Not from inside this proxy's own callback.
    DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive), path, ticket, generation] {
      if (!alive.expired() && m_ownerEpoch.current(generation) && m_jobs.contains(path) && m_jobs.at(path).ticket == ticket) {
        m_jobs.erase(path);
      }
    });
  };
  if (!remember || undoable) {
    settle(remember);
    return;
  }
  job.proxy->getPropertyAsync("Undoable")
      .onInterface(kJobInterface)
      .uponReplyInvoke([alive = std::weak_ptr<bool>(m_alive), settle](std::optional<sdbus::Error> error,
                                                                       sdbus::Variant value) {
        if (!alive.expired()) {
          settle(!error.has_value() && value.get<bool>());
        }
      });
}

std::vector<DesktopFileOps::Progress> DesktopFileOps::progress() const {
  const auto now = std::chrono::steady_clock::now();
  std::vector<std::pair<std::uint64_t, Progress>> shown;
  for (const auto& [path, job] : m_jobs) {
    if (!job.kind.has_value() || job.phase != Phase::Running || now - job.started < kShowAfter) {
      continue;
    }
    // Bytes when there are any; a tree of empty files moves by its file count.
    const auto [done, total] = job.totalBytes > 0 ? std::pair{job.doneBytes, job.totalBytes}
                                                  : std::pair{job.doneFiles, job.totalFiles};
    const double fraction = total == 0 ? 0.0 : static_cast<double>(done) / static_cast<double>(total);
    shown.emplace_back(
        job.ticket.id,
        Progress{
            .path = path,
            .kind = *job.kind,
            .state = job.state,
            .items = job.own ? job.items : static_cast<std::size_t>(job.totalFiles),
            .current = job.state == State::Asks && !job.asked.empty() ? job.asked : job.current,
            .destination = job.destination,
            // Whole percents, all a bar can show: the daemon reports ten times a second.
            .fraction = std::round(static_cast<float>(std::clamp(fraction, 0.0, 1.0)) * 100.0F) / 100.0F,
        }
    );
  }
  std::ranges::sort(shown, {}, &std::pair<std::uint64_t, Progress>::first);
  std::vector<Progress> out;
  for (auto& [_, progress] : shown) {
    out.push_back(std::move(progress));
  }
  return out;
}

void DesktopFileOps::progressChanged() {
  auto now = progress();
  if (now == m_lastProgress) {
    return;
  }
  m_lastProgress = std::move(now);
  if (m_onProgress) {
    m_onProgress();
  }
}

void DesktopFileOps::call(const std::string& path, const char* method) {
  if (const auto it = m_jobs.find(path); it != m_jobs.end()) {
    it->second.proxy->callMethodAsync(method)
        .onInterface(kJobInterface)
        .uponReplyInvoke(logReply(kLog, method, ReplyFailure::Debug));
  }
}

void DesktopFileOps::cancel(const std::string& path) { call(path, "Cancel"); }
void DesktopFileOps::resume(const std::string& path) { call(path, "Resume"); }

bool DesktopFileOps::undo() {
  if (m_manager == nullptr || m_undo.empty()) {
    return false;
  }
  const std::string job = m_undo.back();
  m_undo.pop_back();
  try {
    m_manager->callMethodAsync("Undo")
        .onInterface(kInterface)
        .withArguments(sdbus::ObjectPath{job})
        .uponReplyInvoke([this, alive = std::weak_ptr<bool>(m_alive), job, generation = m_ownerEpoch.ticket()](std::optional<sdbus::Error> error,
                                                                             sdbus::ObjectPath undoJob) {
          if (alive.expired() || !m_ownerEpoch.current(generation)) {
            return;
          }
          if (error.has_value()) {
            // The daemon quits after 10 min idle and forgets its jobs, and Files may have undone this one: try the
            // next older entry.
            kLog.debug("undo of {} not possible: {}", job, error->getMessage());
            undo();
            return;
          }
          kLog.debug("desktop undo {} as {}", job, std::string(undoJob));
          // Followed so a clash during the undo keeps both instead of waiting for an answer; not undoable again.
          track(std::string(undoJob), Kind::Undo, 0);
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("undo of {} failed: {}", job, e.getMessage());
    return false;
  }
  return true;
}
