// A crawled temp tree changes on disk; the live index must show each change: by inotify within 1 s in watched
// folders, by sweep() in a folder too old to be watched.
#include "crawler.h"
#include "index_db.h"
#include "live_index.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace andromeda::index;

namespace {
  int g_failures = 0;

  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++g_failures;
    }
  }

  void write(const fs::path& p) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << "x";
  }

  bool found(const IndexDb& db, const char* query, const std::string& name) {
    for (const FileRow& row : db.queryNames(query, 50)) {
      if (row.name == name) {
        return true;
      }
    }
    return false;
  }

  bool isRepo(const IndexDb& db, const std::string& name) {
    for (const FileRow& row : db.queryNames(name, 50, FileKind::Repo)) {
      if (row.name == name && row.type == EntryType::Repo) {
        return true;
      }
    }
    return false;
  }

  // Reads events until 100 ms pass without one (at most 1 s), then applies them.
  void settle(LiveIndex& live, int fd) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    pollfd p{.fd = fd, .events = POLLIN, .revents = 0};
    while (std::chrono::steady_clock::now() < deadline && poll(&p, 1, 100) > 0) {
      live.readEvents();
    }
    live.flush();
  }

  std::int64_t sizeOf(const IndexDb& db, const std::string& name) {
    const auto rows = db.queryNames(name, 1);
    return rows.empty() ? -1 : rows.front().size;
  }

  void makeOld(const fs::path& p) {
    const timespec old[2] = {{.tv_sec = 1'000'000'000, .tv_nsec = 0}, {.tv_sec = 1'000'000'000, .tv_nsec = 0}};
    utimensat(AT_FDCWD, p.c_str(), old, 0);
  }
} // namespace

int main() {
  const fs::path root = fs::temp_directory_path() / ("live-test-" + std::to_string(getpid()));
  write(root / "Documents/start.txt");
  write(root / "Archive/2001/old-notes.txt");
  makeOld(root / "Archive/2001");
  makeOld(root / "Archive");
  {
    IndexDb bulk(root / "state/index.db", true);
    crawl(bulk, {root});
    bulk.finishBulk();
  }
  IndexDb db(root / "state/index.db");
  LiveIndex live(db, {root});
  const int fd = live.start();
  check(fd >= 0, "inotify starts");

  write(root / "Documents/new-report.txt");
  settle(live, fd);
  check(found(db, "new-report", "new-report.txt"), "a new file is found");

  fs::rename(root / "Documents/new-report.txt", root / "Documents/renamed-report.txt");
  settle(live, fd);
  check(!found(db, "new-report", "new-report.txt"), "a renamed file loses its old name");
  check(found(db, "renamed", "renamed-report.txt"), "a renamed file is found by its new name");

  write(root / "Documents/topic/first-topic.txt");
  settle(live, fd);
  fs::rename(root / "Documents/topic", root / "Documents/topic-moved");
  settle(live, fd);
  write(root / "Documents/topic-moved/after-move.txt");
  settle(live, fd);
  check(found(db, "after-move", "after-move.txt"), "a renamed folder stays watched");

  write(root / "Documents/project/sub/deep-note.md");
  settle(live, fd);
  check(found(db, "deep-note", "deep-note.md"), "a file in a new folder tree is found");
  write(root / "Documents/project/sub/later-note.md");
  settle(live, fd);
  check(found(db, "later-note", "later-note.md"), "a new folder is watched");

  fs::remove_all(root / "Documents/project");
  settle(live, fd);
  check(!found(db, "deep-note", "deep-note.md"), "a deleted tree is gone");

  write(root / "Archive/2001/late-file.txt");
  settle(live, fd);
  check(!found(db, "late-file", "late-file.txt"), "an old folder is not watched");
  live.sweep();
  check(found(db, "late-file", "late-file.txt"), "sweep finds a change in an unwatched folder");

  // A file written in place leaves its folder's time as it was.
  std::ofstream(root / "Archive/2001/old-notes.txt") << "more text";
  live.sweep();
  check(sizeOf(db, "old-notes.txt") == 1, "a file written in place in an unwatched folder is not seen by folder times");
  live.beginSweep(1000); // from wherever the last one stopped to the end
  live.sweepSlice(std::chrono::milliseconds::max());
  live.beginSweep(1000);
  live.sweepSlice(std::chrono::milliseconds::max());
  live.flush();
  check(sizeOf(db, "old-notes.txt") == 9, "a sweep that reads folders again finds it");

  // A file added while its folder is read: the folder's stored time must not hide it from the next sweep.
  for (int i = 0; i < 3000; ++i) {
    std::ofstream(root / "Archive/2001" / ("filler-" + std::to_string(i))) << "x";
  }
  const int reads = inotify_init1(IN_CLOEXEC);
  inotify_add_watch(reads, (root / "Archive/2001").c_str(), IN_CLOSE_NOWRITE);
  std::thread racer([&] {
    std::array<char, 4096> event{};
    if (read(reads, event.data(), event.size()) > 0) {
      std::ofstream(root / "Archive/2001/raced.txt") << "x";
    }
  });
  live.sweep();
  racer.join();
  close(reads);
  live.sweep();
  check(found(db, "raced", "raced.txt"), "a file added while its folder is read is found by the next sweep");

  // The disk is full while a folder is rescanned.
  write(root / "Documents/while-full.txt");
  std::signal(SIGXFSZ, SIG_IGN);
  rlimit before{};
  getrlimit(RLIMIT_FSIZE, &before);
  const rlimit none{.rlim_cur = 0, .rlim_max = before.rlim_max};
  setrlimit(RLIMIT_FSIZE, &none);
  settle(live, fd);
  check(live.writeFailed() && live.dirty(), "a folder that could not be written stays dirty");
  setrlimit(RLIMIT_FSIZE, &before);
  live.flush();
  check(!live.writeFailed() && !live.dirty() && found(db, "while-full", "while-full.txt"), "and is written later");

  // More events than the kernel keeps: the ones it dropped may be of any watched folder.
  write(root / "Downloads/in-place.txt");
  write(root / "Documents/noise-a.txt");
  write(root / "Documents/noise-b.txt");
  settle(live, fd);
  int queued = 16384;
  std::ifstream("/proc/sys/fs/inotify/max_queued_events") >> queued;
  for (int i = 0; i <= queued; ++i) {
    close(open((root / (i % 2 == 0 ? "Documents/noise-a.txt" : "Documents/noise-b.txt")).c_str(), O_WRONLY | O_CLOEXEC));
  }
  std::ofstream(root / "Downloads/in-place.txt") << "more text";
  settle(live, fd);
  check(sizeOf(db, "in-place.txt") == 9, "a file written in place while events were dropped is read again");

  fs::create_directories(root / "Documents/repo");
  write(root / "Documents/repo/code-file.c");
  settle(live, fd);
  check(found(db, "code-file", "code-file.c"), "file in a plain folder is found");
  write(root / "Documents/repo/.git/HEAD");
  settle(live, fd);
  check(found(db, "code-file", "code-file.c"), "a folder that becomes a git checkout keeps its files");
  check(isRepo(db, "repo"), "a folder that becomes a git checkout is a repo");
  fs::remove_all(root / "Documents/repo/.git");
  settle(live, fd);
  check(!isRepo(db, "repo") && found(db, "code-file", "code-file.c"), "a checkout without .git is a plain folder again");

  // An overflow sweep during a sliced sweep compares the folders the slices already passed too.
  constexpr int kMany = 130; // more than one 64-folder step of a slice
  for (int i = 0; i < kMany; ++i) {
    write(root / "Many" / ("d" + std::to_string(i)) / "first.txt");
  }
  settle(live, fd);
  live.beginSweep();
  check(!live.sweepSlice(std::chrono::milliseconds(0)), "a zero-budget slice stops part way");
  for (int i = 0; i < kMany; ++i) {
    write(root / "Many" / ("d" + std::to_string(i)) / ("again-" + std::to_string(i) + ".txt"));
  }
  live.sweep();
  bool allFound = true;
  for (int i = 0; i < kMany; ++i) {
    const std::string name = "again-" + std::to_string(i);
    allFound = allFound && found(db, name.c_str(), name + ".txt");
  }
  check(allFound, "a sweep during a sliced sweep finds changes in every folder");

  // A drive that is opened and taken out while the index runs.
  const fs::path stick = root.string() + "-stick";
  write(stick / "photo-one.txt");
  write(stick / "trip/2025/photo-two.txt");
  live.setRoots({.kept = {root}, .opened = {stick}});
  write(root / "Documents/photo-home.txt");
  live.readEvents();
  check(live.dirty() && !live.readsOpenedDrive(), "changes at home come before a new drive");
  check(!live.flush(std::chrono::milliseconds(0)) && found(db, "photo", "photo-home.txt"), "a zero-budget flush reads one folder");
  while (!live.flush(std::chrono::milliseconds(0))) {
  }
  check(found(db, "photo-one", "photo-one.txt") && found(db, "photo-two", "photo-two.txt"), "files on an opened drive are found");
  check(db.queryNames("photo", 9).front().name == "photo-home.txt", "home comes before the drive");
  const auto toRead = [&](const std::string& name) {
    return std::ranges::any_of(db.contentTasks(-1), [&](const ContentTask& task) { return task.path.ends_with(name); });
  };
  check(toRead("photo-home.txt") && !toRead("photo-one.txt"), "files on an opened drive are not read for their text");
  write(stick / "photo-three.txt");
  std::ofstream(stick / "photo-one.txt") << "changed";
  settle(live, fd);
  check(found(db, "photo-three", "photo-three.txt"), "a file added to an opened drive is found");
  check(!toRead("photo-one.txt") && !toRead("photo-three.txt"), "nor after a change");
  live.setRoots({.kept = {root}, .opened = {}});
  check(!found(db, "photo-one", "photo-one.txt") && found(db, "photo-home", "photo-home.txt"), "a drive taken out is gone at once");
  write(stick / "photo-late.txt");
  settle(live, fd);
  check(!found(db, "photo-late", "photo-late.txt"), "and no longer followed");
  fs::remove_all(stick);

  fs::remove_all(root);
  std::printf(g_failures == 0 ? "PASS\n" : "%d failures\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
