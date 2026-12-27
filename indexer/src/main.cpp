#include "content_worker.h"
#include "crawler.h"
#include "index_db.h"
#include "live_index.h"
#include "protocols/crash_capture.h"
#include "protocols/xdg_dirs.h"
#include "query_server.h"
#include "roots.h"

#include "protocols/heap.h"

#include <fcntl.h>
#include <malloc.h>
#include <poll.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <filesystem>
#include <future>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {

  std::filesystem::path dbPath() { return std::filesystem::path(xdg::stateHome()) / "andromeda" / "index.db"; }

  // Empty without a runtime directory: clients (IndexClient::socketPath) have no path either.
  std::filesystem::path socketPath() {
    const std::string runtime = xdg::runtimeDir();
    return runtime.empty() ? std::filesystem::path() : std::filesystem::path(runtime) / "andromeda-index.sock";
  }

  int usage() {
    std::fprintf(stderr, "usage: andromeda-index crawl [root] | serve [root] | watch [root] | query <text> [limit]\n");
    return 2;
  }

  // The folder the caller names, else everything This PC covers.
  andromeda::index::SearchRoots rootsFrom(int argc, char** argv) {
    return argc > 2 ? andromeda::index::SearchRoots{.kept = {argv[2]}, .opened = {}} : andromeda::index::searchRoots(xdg::home());
  }

  // A crawl builds a fresh file and swaps it in, so readers never see a half-built index.
  bool crawlInto(const std::filesystem::path& target, const std::vector<std::filesystem::path>& roots) {
    std::filesystem::path fresh = target;
    fresh += ".new";
    std::filesystem::create_directories(target.parent_path());
    std::filesystem::remove(fresh);
    const auto start = std::chrono::steady_clock::now();
    andromeda::index::CrawlStats stats;
    {
      andromeda::index::IndexDb bulk(fresh, true);
      if (!bulk.ok()) {
        return false;
      }
      stats = andromeda::index::crawl(bulk, roots);
      bulk.finishBulk();
    }
    // The write-ahead log of the file being replaced must not be replayed into the new one.
    for (const char* suffix : {"-wal", "-shm"}) {
      std::filesystem::path old = target;
      old += suffix;
      std::filesystem::remove(old);
    }
    std::filesystem::rename(fresh, target);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    std::printf("%lld files, %lld folders, %lld skipped folders in %lld ms (walk %lld, db writer %lld)\n",
                static_cast<long long>(stats.files), static_cast<long long>(stats.folders),
                static_cast<long long>(stats.skippedFolders), static_cast<long long>(ms.count()),
                static_cast<long long>(stats.walkMs), static_cast<long long>(stats.dbMs));
    std::fflush(stdout);
    return true;
  }

} // namespace

int main(int argc, char** argv) {
  andromeda::crash::install("andromeda-index", ANDROMEDA_RELEASE);
  using namespace andromeda::index;
  if (argc < 2) {
    return usage();
  }
  const std::string command = argv[1];
  if (command == "crawl") {
    return crawlInto(dbPath(), rootsFrom(argc, argv).kept) ? 0 : 1;
  }
  if (command == "watch" || command == "serve") {
    constexpr int kQuietMs = 200;
    constexpr int kBurstMs = 2000; // a folder that never goes quiet is still rescanned this often
    constexpr int kSweepMs = 10 * 60 * 1000;
    constexpr int kSliceMs = 8; // longest a query waits behind a slice of a sweep or a flush
    // An opened drive cannot be ejected in the moment one of its folders is read, so a slice on it is followed by a rest
    // of this many times its length.
    constexpr int kDriveRest = 5;
    // The files are compared at a quarter of a core: an answer is checked against the disk anyway.
    constexpr int kFilesRest = 3;
    constexpr auto kBatteryRecheck = std::chrono::minutes(1);
    constexpr auto kBatteryAnswer = std::chrono::milliseconds(20);
    // The names and database pages a search loads stay until none came for this long: more than a pause in typing. The
    // next one loads them again (0.1 s of CPU for 220k files), so searches just further apart than this cost 0.3 % of a core.
    constexpr int kKeepMs = 30 * 1000;
    const bool serve = command == "serve";
    // A write to an extract helper that died must fail with EPIPE, not end the daemon.
    std::signal(SIGPIPE, SIG_IGN);
    // One heap for both threads, so malloc_trim gives back what the content worker freed.
    mallopt(M_ARENA_MAX, 1);
    // Opened first: poll() then reports a drive that is mounted while the first crawl runs.
    const int mounts = open(kMountTable, O_RDONLY | O_CLOEXEC);
    const SearchRoots roots = rootsFrom(argc, argv);
    // The socket listens before the first crawl, so early clients wait in the backlog instead of failing.
    const int listenFd = serve ? QueryServer::listenSocket(socketPath()) : -1;
    if (serve && listenFd < 0) {
      std::perror("andromeda-index: socket");
      return 1;
    }
    if (!indexIsCurrent(dbPath(), roots.kept.front()) && !crawlInto(dbPath(), roots.kept)) {
      return 1;
    }
    IndexDb db(dbPath());
    if (!db.ok()) {
      return 1;
    }
    // Opened drives are read again at each start: FAT keeps no time that shows what changed on another computer.
    db.setRoots(roots.kept);
    LiveIndex live(db, roots.kept, dbPath().replace_filename("index.seen"));
    std::optional<QueryServer> server;
    std::optional<ContentWorker> content;
    if (serve) {
      server.emplace(db, live, listenFd);
      content.emplace(dbPath());
    }
    const int fd = live.start();
    if (fd < 0) {
      return 1;
    }
    live.setRoots(roots);
    using Clock = std::chrono::steady_clock;
    // Changes made while no watcher ran are found by a sweep at start; it runs in slices, so queries are answered
    // from the first loop pass (a cold start sweep of 30k folders took 1.2 s).
    auto sweepStart = Clock::now();
    live.beginSweep(true);
    auto sliceAt = Clock::now();   // when the sweep that runs goes on
    auto batteryAt = Clock::now(); // when a sweep of files asks for the battery again
    std::future<bool> battery;     // asked on a thread: the firmware of a laptop takes up to 40 ms
    auto nextSweep = Clock::now() + std::chrono::milliseconds(kSweepMs);
    auto quietAt = Clock::now();
    auto restedAt = Clock::now();
    std::optional<Clock::time_point> burstStart; // first event not yet flushed
    std::optional<Clock::time_point> releaseAt;  // set while the loop holds memory it can load again; only a search moves it
    while (true) {
      // Events only mark folders dirty; rescans wait for kQuietMs after the last event, so a burst costs one
      // pass, but no longer than kBurstMs after the first. Queries do not move that deadline.
      auto wakeAt = live.sweeping() ? sliceAt : nextSweep;
      if (live.dirty()) {
        wakeAt = std::min(wakeAt, std::max(quietAt, restedAt));
      }
      if (releaseAt && !live.sweeping()) {
        wakeAt = std::min(wakeAt, *releaseAt);
      }
      const auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(wakeAt - Clock::now()).count();
      std::vector<pollfd> fds{{.fd = fd, .events = POLLIN, .revents = 0},
                              {.fd = mounts, .events = POLLPRI, .revents = 0}};
      if (server) {
        server->addPollFds(fds);
      }
      const bool swept = !live.sweeping();
      if (poll(fds.data(), fds.size(), static_cast<int>(std::max<long long>(0, timeout))) > 0) {
        if (fds[0].revents != 0) {
          live.readEvents();
          const auto at = Clock::now();
          if (!burstStart) {
            burstStart = at;
          }
          quietAt =
              std::min(at + std::chrono::milliseconds(kQuietMs), *burstStart + std::chrono::milliseconds(kBurstMs));
        }
        if (fds[1].revents != 0) {
          live.setRoots(rootsFrom(argc, argv));
          releaseAt = releaseAt.value_or(Clock::now() + std::chrono::milliseconds(kKeepMs));
        }
        // Lost events and a mount begin one.
        if (swept && live.sweeping()) {
          sweepStart = Clock::now();
        }
        if (server && server->handle(std::span(fds).subspan(2))) {
          releaseAt = Clock::now() + std::chrono::milliseconds(kKeepMs);
          if (const auto stale = server->takeStale(); !stale.empty()) {
            content->readFirst(live.recheck(stale));
          }
        }
      }
      const auto now = Clock::now();
      if (live.dirty() && now >= std::max(quietAt, restedAt)) {
        // Files on opened drives have no text to read.
        const bool textChanged = !live.readsOpenedDrive();
        live.flush(std::chrono::milliseconds(kSliceMs));
        releaseAt = releaseAt.value_or(now + std::chrono::milliseconds(kKeepMs));
        if (textChanged && content && (!live.dirty() || live.readsOpenedDrive())) {
          content->wakeLive();
        }
        if (live.readsOpenedDrive()) {
          const auto end = Clock::now();
          restedAt = end + kDriveRest * (end - now);
        }
      } else if (live.sweeping() && now >= sliceAt) {
        // What it finds has nobody to read it while the battery is low.
        if (live.comparingFiles() && !battery.valid() && now >= batteryAt) {
          batteryAt = now + kBatteryRecheck;
          battery = std::async(std::launch::async, [] { return batteryLow(ContentWorker::kLowBattery); });
        }
        const bool asking = battery.valid() && battery.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
        if (!asking && battery.valid() && battery.get()) {
          live.postponeFiles();
        }
        const bool files = live.comparingFiles();
        if (files && asking) {
          sliceAt = now + kBatteryAnswer;
        } else if (live.sweepSlice(std::chrono::milliseconds(kSliceMs))) {
          if (const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - sweepStart).count();
              ms >= 100) {
            std::fprintf(stderr, "sweep %lld ms, watching %zu folders\n", static_cast<long long>(ms), live.watchCount());
          }
          if (content) {
            content->wake();
          }
          releaseAt = releaseAt.value_or(Clock::now());
          nextSweep = Clock::now() + std::chrono::milliseconds(kSweepMs);
        } else if (files) {
          const auto end = Clock::now();
          sliceAt = end + kFilesRest * (end - now);
        }
      } else if (!live.sweeping() && now >= nextSweep) {
        sweepStart = now;
        live.beginSweep(false);
      }
      if (!live.dirty()) {
        burstStart.reset();
      }
      if (!live.sweeping() && releaseAt && Clock::now() >= *releaseAt) {
        db.releaseMemory();
        heap::releaseFree();
        releaseAt.reset();
      }
    }
  }
  if (command == "query" && argc > 2) {
    const IndexDb db(dbPath());
    if (!db.ok()) {
      return 1;
    }
    const int limit = argc > 3 ? std::atoi(argv[3]) : 20;
    const auto start = std::chrono::steady_clock::now();
    const auto rows = db.queryNames(argv[2], limit);
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
    for (const FileRow& row : rows) {
      std::printf("%s\n", row.path.c_str());
    }
    std::fprintf(stderr, "%zu rows in %lld us\n", rows.size(), static_cast<long long>(us.count()));
    return 0;
  }
  return usage();
}
