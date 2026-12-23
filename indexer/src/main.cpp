#include "content_worker.h"
#include "crawler.h"
#include "index_db.h"
#include "live_index.h"
#include "protocols/crash_capture.h"
#include "protocols/xdg_dirs.h"
#include "query_server.h"
#include "roots.h"

#include "protocols/heap.h"

#include <malloc.h>
#include <poll.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <filesystem>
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
  std::vector<std::filesystem::path> rootsFrom(int argc, char** argv) {
    return argc > 2 ? std::vector<std::filesystem::path>{argv[2]} : andromeda::index::searchRoots(xdg::home());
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
    return crawlInto(dbPath(), rootsFrom(argc, argv)) ? 0 : 1;
  }
  if (command == "watch" || command == "serve") {
    constexpr int kQuietMs = 200;
    constexpr int kBurstMs = 2000; // a folder that never goes quiet is still rescanned this often
    constexpr int kSweepMs = 10 * 60 * 1000;
    constexpr int kSliceMs = 8; // longest a query waits behind a sweep slice
    const bool serve = command == "serve";
    // A write to an extract helper that died must fail with EPIPE, not end the daemon.
    std::signal(SIGPIPE, SIG_IGN);
    // One heap for both threads, so malloc_trim gives back what the content worker freed.
    mallopt(M_ARENA_MAX, 1);
    const std::vector<std::filesystem::path> roots = rootsFrom(argc, argv);
    // The socket listens before the first crawl, so early clients wait in the backlog instead of failing.
    const int listenFd = serve ? QueryServer::listenSocket(socketPath()) : -1;
    if (serve && listenFd < 0) {
      std::perror("andromeda-index: socket");
      return 1;
    }
    if (!indexIsCurrent(dbPath(), roots.front()) && !crawlInto(dbPath(), roots)) {
      return 1;
    }
    IndexDb db(dbPath());
    if (!db.ok()) {
      return 1;
    }
    db.setRoots(roots);
    std::optional<QueryServer> server;
    std::optional<ContentWorker> content;
    if (serve) {
      db.loadNames();
      server.emplace(db, listenFd);
      content.emplace(dbPath());
    }
    LiveIndex live(db, roots);
    const int fd = live.start();
    if (fd < 0) {
      return 1;
    }
    using Clock = std::chrono::steady_clock;
    // Changes made while no watcher ran are found by a sweep at start; it runs in slices, so queries are answered
    // from the first loop pass (a cold start sweep of 30k folders took 1.2 s).
    auto sweepStart = Clock::now();
    live.beginSweep();
    std::fprintf(stderr, "watching %zu folders\n", live.watchCount());
    auto nextSweep = Clock::now() + std::chrono::milliseconds(kSweepMs);
    auto quietAt = Clock::now();
    std::optional<Clock::time_point> burstStart; // first event not yet flushed
    while (true) {
      // Events only mark folders dirty; rescans wait for kQuietMs after the last event, so a burst costs one
      // pass, but no longer than kBurstMs after the first. Queries do not move that deadline.
      const auto wakeAt = live.sweeping() ? Clock::now() : live.dirty() ? quietAt : nextSweep;
      const auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(wakeAt - Clock::now()).count();
      std::vector<pollfd> fds{{.fd = fd, .events = POLLIN, .revents = 0}};
      if (server) {
        server->addPollFds(fds);
      }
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
        if (server) {
          server->handle(std::span(fds).subspan(1));
        }
      }
      const auto now = Clock::now();
      if (live.sweeping()) {
        if (live.sweepSlice(std::chrono::milliseconds(kSliceMs))) {
          live.flush();
          if (const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - sweepStart).count();
              ms >= 100) {
            std::fprintf(stderr, "sweep %lld ms\n", static_cast<long long>(ms));
          }
          if (content) {
            content->wake();
          }
          // A sweep's folder list is freed at once; give the pages back instead of keeping them in the heap.
          heap::releaseFree();
          nextSweep = Clock::now() + std::chrono::milliseconds(kSweepMs);
        }
      } else if (live.dirty() && now >= quietAt) {
        live.flush();
        if (content) {
          content->wakeLive();
        }
      } else if (now >= nextSweep) {
        // Folders still waiting for quiet are rescanned when the sweep ends.
        sweepStart = now;
        live.beginSweep();
      }
      if (!live.dirty()) {
        burstStart.reset();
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
