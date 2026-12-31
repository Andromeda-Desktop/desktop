// Crawl a temp tree and check what name search finds: skip rules, short queries, ranking, re-crawl after delete.
#include "content_worker.h"
#include "crawler.h"
#include "index_db.h"
#include "live_index.h"
#include "passage.h"
#include "query_server.h"
#include "roots.h"

#include <sqlite3.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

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

  void touch(const fs::path& p) {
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

  // What Player and Photos show of the whole computer: the user's own files, none of a program or a project.
  void ownFilesOfAKind(const fs::path& root) {
    const fs::path home = root / "own";
    const fs::path drive = root / "drive";
    for (const char* name : {"Downloads/film.mp4", "Downloads/setup.dll", "Downloads/Dark/e1.mkv", "loose.webm", "Films/a.vob",
                             "Clips/scan.ts", // a TypeScript file more often than a recording
                             "Games/Quest/quest.pak", "Games/Quest/videos/intro.webm", "code/app/package.json",
                             "code/app/public/hero.mp4", "code/repo/.git/HEAD", "code/repo/demo.mp4", "phone/WhatsApp Voice Notes/v.mp4",
                             "phone/WhatsApp Video/VID-1.mp4", ".hidden/x.mp4", "Edit/cut.kdenlive", "Edit/raw.mov"}) {
      touch(home / name);
    }
    std::ofstream(home / "empty.mp4").flush();
    touch(drive / "Movies/b.mkv");
    touch(drive / "steamapps/common/Game/end.mp4");
    std::ofstream(root / "user-dirs.dirs") << "# comment\nXDG_DOWNLOAD_DIR=\"$HOME/Hentede filer/\"\nXDG_MUSIC_DIR=\"/mnt/music\"\n";
    const std::vector<std::string> own = ownFolders(home, root);
    check(std::ranges::contains(own, (home / "Hentede filer").string()) && std::ranges::contains(own, "/mnt/music"),
          "the user's folders by their names here");

    IndexDb db(root / "own.db", true);
    crawl(db, {home, drive});
    db.finishBulk();
    db.loadNames();
    db.setOwnFolders(own);
    const auto all = [&](FileKind kind, std::size_t bytes) {
      std::vector<std::string> out;
      std::int64_t after = 0;
      do {
        const FilePage page = db.filesOf(kind, after, bytes);
        for (const FileRow& row : page.rows) {
          out.push_back(fs::path(row.path).lexically_relative(root).string());
        }
        after = page.next;
      } while (after != 0);
      std::ranges::sort(out);
      return out;
    };
    const std::vector<std::string> expected{"drive/Movies/b.mkv", "own/Downloads/Dark/e1.mkv", "own/Downloads/film.mp4", "own/Films/a.vob",
                                            "own/loose.webm", "own/phone/WhatsApp Video/VID-1.mp4"};
    check(all(FileKind::Video, 1 << 20) == expected, "every video that is the user's own");
    check(all(FileKind::Video, 1) == expected, "the same in pages of one");

    // Each change that can give another answer has another number, a change of another kind has not.
    const auto films = *db.idOf((home / "Films").string());
    auto seen = db.changes(FileKind::Video);
    db.add(films, "notes.txt", 1, 1, EntryType::File);
    check(db.changes(FileKind::Video) == seen, "a text file is no news about videos");
    const std::int64_t added = db.add(films, "new.mp4", 1, 1, EntryType::File);
    check(db.changes(FileKind::Video) != std::exchange(seen, db.changes(FileKind::Video)), "a new video is");
    db.update(added, 2, 3);
    check(db.changes(FileKind::Video) != std::exchange(seen, db.changes(FileKind::Video)), "a video that grew is");
    const std::int64_t library = db.add(films, "libgame.so.2", 1, 1, EntryType::File);
    check(db.changes(FileKind::Video) != std::exchange(seen, db.changes(FileKind::Video)) && all(FileKind::Video, 1 << 20).size() == 5,
          "a library makes its folder one of a program");
    db.removeTree(library);
    check(db.changes(FileKind::Video) != std::exchange(seen, db.changes(FileKind::Video)) && all(FileKind::Video, 1 << 20).size() == 7,
          "without it the folder is the user's again");
    db.removeTree(added);
    check(db.changes(FileKind::Video) != std::exchange(seen, db.changes(FileKind::Video)) && all(FileKind::Video, 1 << 20) == expected,
          "a video that is gone");
    db.setType(films, EntryType::Repo);
    check(db.changes(FileKind::Video) != std::exchange(seen, db.changes(FileKind::Video)) && all(FileKind::Video, 1 << 20).size() == 5,
          "a folder that became a repository");
    db.setRoots({home, drive, root / "empty"});
    check(db.changes(FileKind::Video) != std::exchange(seen, db.changes(FileKind::Video)), "a drive that came, also without a video");
    db.setRoots({home});
    check(db.changes(FileKind::Video) != seen && all(FileKind::Video, 1 << 20).size() == 4, "drives that are gone");
    check(db.filesOf(FileKind::Image, 0, 1).rows.empty(), "no pictures here");
  }

  // The files to read, against a model: whatever order files come, change, go and are read in, and however often the
  // index is opened again, the list holds the readable files whose text is not stored for their present time.
  void contentTasksFollowTheFiles(const fs::path& file) {
    struct Known {
      bool readable;
      std::int64_t mtime;
      std::int64_t size;
      std::int64_t readAt = -1; // the file's time when its text was stored
      bool nameOnly = false;
    };
    std::map<std::int64_t, Known> files;
    std::mt19937 random(20261225);
    const auto below = [&](std::uint32_t n) { return static_cast<std::int64_t>(random() % n); };
    const auto size = [&] { return IndexDb::kMaxContentFile + below(4) - 2; };
    auto db = std::make_unique<IndexDb>(file);
    const std::int64_t folder = db->add(0, "/home", 0, 0, EntryType::Folder);
    const auto listed = [&] {
      std::vector<std::pair<std::int64_t, std::int64_t>> all;
      for (auto tasks = db->contentTasks(7); !tasks.empty(); tasks = db->contentTasks(7, 0, &tasks.back())) {
        for (const ContentTask& task : tasks) {
          all.emplace_back(task.mtime, task.id);
        }
      }
      return all;
    };
    const auto expected = [&] {
      std::vector<std::pair<std::int64_t, std::int64_t>> all;
      for (const auto& [id, known] : files) {
        if (known.readable && known.size <= IndexDb::kMaxContentFile && known.readAt != known.mtime && !known.nameOnly) {
          all.emplace_back(known.mtime, id);
        }
      }
      std::ranges::sort(all, std::ranges::greater{});
      return all;
    };
    const auto change = [&](int step) {
      const std::int64_t event = files.empty() ? 0 : below(75);
      auto at = files.begin();
      std::advance(at, files.empty() ? 0 : below(static_cast<std::uint32_t>(files.size())));
      if (event < 25) {
        const bool readable = below(3) != 0;
        const Known known{.readable = readable, .mtime = 1 + below(30), .size = size()};
        const std::string name = std::to_string(step) + (readable ? (below(2) == 0 ? ".txt" : ".pdf") : ".bin");
        files.insert_or_assign(db->add(folder, name, known.mtime, known.size, EntryType::File), known);
      } else if (event < 45) {
        at->second.mtime = 1 + below(30);
        at->second.size = size();
        db->update(at->first, at->second.mtime, at->second.size);
      } else if (event < 55) {
        db->removeTree(at->first);
        files.erase(at);
      } else if (event < 58) {
        db->keepNameOnly(at->first);
        at->second.nameOnly = true;
      } else {
        at->second.nameOnly = false;
        // Read at its present time, or changed while it was read.
        at->second.readAt = below(4) == 0 ? 0 : at->second.mtime;
        if (below(2) == 0) {
          db->markExtracting(at->first, at->second.readAt);
        }
        db->storeContent(at->first, at->second.readAt, below(3) == 0 ? std::nullopt : std::optional<std::string>("text"));
      }
    };
    const auto raw = [&](const char* sql) {
      sqlite3* other = nullptr;
      sqlite3_open(file.c_str(), &other);
      check(sqlite3_exec(other, sql, nullptr, nullptr, nullptr) == SQLITE_OK, sql);
      sqlite3_close(other);
    };
    for (int step = 0; step < 3000; ++step) {
      if (const std::int64_t event = below(80); event < 75) {
        change(step);
      } else {
        db.reset();
        if (event == 79) {
          // An index from before the list existed.
          raw("DROP TRIGGER file_added; DROP TRIGGER file_changed; DROP TRIGGER file_removed; DROP TRIGGER text_read;"
              "DROP TABLE pending; DROP TABLE listing; DROP INDEX folders; PRAGMA user_version = 4;");
          check(indexIsCurrent(file, "/home"), "an index without the list is completed, not built again");
        } else if (event == 78) {
          // An index whose text was read by a version that could read other files.
          raw("DELETE FROM pending; UPDATE listing SET rules = rules + 1;");
        }
        db = std::make_unique<IndexDb>(file);
        // The list is completed while files change, and by the next start when this one ends early.
        while (db->completeContentTasks(16)) {
          change(step);
          if (below(20) == 0) {
            db = std::make_unique<IndexDb>(file);
          }
          ++step;
        }
        check(indexIsCurrent(file, "/home"), "an index opened again is current");
      }
      if (listed() != expected()) {
        std::fprintf(stderr, "step %d\n", step);
        check(false, "the files to read are those whose text is missing or old");
        return;
      }
    }
    check(expected().size() > 20, "the model had files to read");
  }

  // Clients come and go while the process runs out of descriptors and gets them back, in any order: the server goes
  // quiet after each event, and every client is answered or turned away in the end.
  void queryServerOutOfDescriptors(const fs::path& root) {
    fs::create_directories(root / "docs");
    IndexDb db(root / "index.db");
    const LiveIndex live(db, {root / "docs"});
    const fs::path path = root / "query.sock";
    QueryServer server(db, live, QueryServer::listenSocket(path));
    // One pass of the daemon's loop, waiting at most `most`.
    const auto turn = [&](std::chrono::milliseconds most) {
      std::vector<pollfd> fds;
      if (const auto until = server.addPollFds(fds)) {
        const auto rest = std::chrono::ceil<std::chrono::milliseconds>(*until - std::chrono::steady_clock::now());
        most = std::clamp(rest, std::chrono::milliseconds(0), most);
      }
      const int ready = poll(fds.data(), fds.size(), static_cast<int>(most.count()));
      if (ready > 0) {
        server.handle(fds);
      }
      return ready;
    };
    rlimit normal{};
    getrlimit(RLIMIT_NOFILE, &normal);
    // -1 while the queue of the socket is full: clients that hung up unaccepted still take their place in it.
    const auto connected = [&] {
      sockaddr_un address{.sun_family = AF_UNIX, .sun_path = {}};
      path.string().copy(address.sun_path, sizeof(address.sun_path) - 1);
      const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
      if (connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        close(fd);
        return -1;
      }
      check(send(fd, "nonsense\n", 9, MSG_NOSIGNAL) == 9, "a client asks");
      return fd;
    };
    std::mt19937 random(20261231);
    std::vector<int> clients;
    bool exhausted = false;
    for (int step = 0; step < 300; ++step) {
      setrlimit(RLIMIT_NOFILE, &normal);
      if (const auto event = random() % 4; event == 0 && clients.size() < 8) {
        if (const int fd = connected(); fd >= 0) {
          clients.push_back(fd);
        }
      } else if (event == 1 && !clients.empty()) {
        const auto at = clients.begin() + static_cast<std::ptrdiff_t>(random() % clients.size());
        close(*at);
        clients.erase(at);
      } else if (event > 1) {
        exhausted = event == 2;
      }
      if (exhausted) {
        const int lowest = dup(0);
        close(lowest);
        const rlimit none{.rlim_cur = static_cast<rlim_t>(lowest), .rlim_max = normal.rlim_max};
        setrlimit(RLIMIT_NOFILE, &none);
      }
      int turns = 0;
      while (turns < 40 && turn(std::chrono::milliseconds(0)) > 0) {
        ++turns;
      }
      if (turns == 40) {
        setrlimit(RLIMIT_NOFILE, &normal);
        std::fprintf(stderr, "step %d\n", step);
        check(false, "a server with nothing it can do sleeps");
        break;
      }
    }
    setrlimit(RLIMIT_NOFILE, &normal);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    // One more that can only be taken once there is a descriptor again.
    int last = -1;
    while ((last = connected()) < 0 && std::chrono::steady_clock::now() < deadline) {
      turn(std::chrono::milliseconds(20));
    }
    const int lowest = dup(0);
    close(lowest);
    const rlimit none{.rlim_cur = static_cast<rlim_t>(lowest), .rlim_max = normal.rlim_max};
    setrlimit(RLIMIT_NOFILE, &none);
    turn(std::chrono::milliseconds(0));
    setrlimit(RLIMIT_NOFILE, &normal);
    clients.push_back(last);
    for (const int fd : clients) {
      char answer = 0;
      ssize_t size = -1;
      while ((size = recv(fd, &answer, 1, MSG_DONTWAIT)) < 0 && std::chrono::steady_clock::now() < deadline) {
        // Long: a server that rests has to say until when.
        turn(std::chrono::seconds(30));
      }
      check(size == 0 || (size == 1 && answer == '\n') || (size < 0 && errno == ECONNRESET), "no client is left waiting");
      check(fd != last || size == 1, "a client that had to wait is answered");
      close(fd);
    }
  }
} // namespace

int main() {
  const fs::path root = fs::temp_directory_path() / ("index-test-" + std::to_string(getpid()));
  touch(root / "Documents/Quarterly Report.pdf");
  touch(root / "Documents/report-draft.txt");
  touch(root / "Downloads/download-helper.sh");
  touch(root / "Documents/notes/Report");
  touch(root / "code/repo/.git/HEAD");
  touch(root / "code/repo/secret-report.c");
  touch(root / ".hidden/report.txt");
  touch(root / "app/node_modules/report.js");
  touch(root / "ab.txt");
  touch(root / "Documents/Résumé Élan.pdf");
  touch(root / "Documents/ОТЧЁТ за год.txt");
  touch(root / "Documents/Straße Æon.md");
  touch(root / "Sdk/build-tools/NOTICE-tools.txt");
  touch(root / "code/app/builddir/build.ninja");
  touch(root / "code/app/builddir/generated-notice.txt");
  touch(root / "code/crate/target/CACHEDIR.TAG");
  touch(root / "code/crate/target/cargo-notice.txt");
  touch(root / ".git/HEAD");
  touch(root / "code/cached-repo/CACHEDIR.TAG");
  touch(root / "code/cached-repo/.git/HEAD");
  touch(root / "code/cached-repo/cached-report.c");
  touch(root / "code/repo-copy/copied-report.c");
  std::ofstream(root / "code/repo-copy/.git") << "gitdir: " << (root / "code/repo/.git/worktrees/repo-copy").string() << "\n";
  touch(root / "code/repo/learning/roadmap.md");
  touch(root / "Documents/learning/roadmap.md");
  touch(root / "Documents/plans/old-roadmap.md.txt");
  touch(root / "go/pkg/mod/cache/download/list");
  touch(root / "go/pkg/mod/lib@v1/gostored.go");
  touch(root / "Android/.knownPackages");
  touch(root / "Android/platform-tools/platform-readme.txt");
  touch(root / "Sdk/ic_media_route_disabled_mtrl_alpha.png");

  {
    // As an earlier version left it.
    fs::create_directories(root / "state");
    std::ofstream(root / "state/index.db").flush();
    fs::permissions(root / "state/index.db", fs::perms(0644));
    IndexDb db(root / "state/index.db", true);
    check(db.ok(), "database opens");
    check(fs::status(root / "state/index.db").permissions() == fs::perms(0600), "nobody else reads the index");
    const auto folder = (root / "Documents").string();
    fs::last_write_time(folder + "/Quarterly Report.pdf", fs::file_time_type::clock::now() + std::chrono::hours(24));
    crawl(db, {root});
    check(db.idOf(folder + "/Quarterly Report.pdf").has_value(), "indexed report");
    const auto newest = db.newestFiles(folder, 1);
    check(newest.size() == 1 && newest.front().name == "Quarterly Report.pdf", "most recent direct file");
    const auto direct = db.newestFiles(folder, 100);
    check(std::ranges::all_of(direct, [&](const FileRow& row) {
      return row.type == EntryType::File && fs::path(row.path).parent_path() == folder && !row.name.starts_with('.');
    }), "exclude subfolders and hidden entries");
    check(db.newestFiles(folder + "/absent", 100).empty(), "no fallback to other folders");
    const LiveIndex live(db, {root});
    QueryServer shelf(db, live, -1);
    check(shelf.answer("newest 1 " + folder).starts_with(folder + "/Quarterly Report.pdf\t"), "folder query over IPC");

    check(found(db, "report", "Quarterly Report.pdf"), "substring match, case-insensitive");
    check(found(db, "quart", "Quarterly Report.pdf"), "name prefix");
    check(found(db, "report", "secret-report.c"), "a file in a repository is found");
    check(!found(db, "report", "copied-report.c"), "a linked worktree is skipped");
    check(!found(db, "report", "cached-report.c"), "a repository with a skip marker keeps its files out");
    const auto roadmaps = db.queryNames("learning roadmap", 10);
    check(roadmaps.size() == 2 && roadmaps[0].path == (root / "Documents/learning/roadmap.md").string()
              && roadmaps[1].path == (root / "code/repo/learning/roadmap.md").string(),
          "words match the name and its folders, a repository last");
    check(db.queryNames("roadmap learning", 10).size() == 2, "the order of the words does not matter");
    check(db.queryNames("learning zzqxwv", 10).empty(), "every word must match");
    check(!found(db, "roadmap", "ic_media_route_disabled_mtrl_alpha.png"), "letters spread over a long name do not match");
    const auto reports = db.queryNames("report", 50);
    const auto typed = db.queryNames("roadmap.md", 10);
    check(typed.size() == 3 && typed[1].path.starts_with((root / "code/repo").string()) && typed[2].name == "old-roadmap.md.txt",
          "a whole name typed finds the file in a repository before names that only contain it");
    check(!found(db, "gostored", "gostored.go"), "Go's module store is skipped");
    check(!found(db, "platform-readme", "platform-readme.txt"), "an Android SDK is skipped");
    const auto inRepo = std::ranges::find(reports, "secret-report.c", &FileRow::name);
    check(inRepo != reports.end() && std::ranges::all_of(inRepo, reports.end(), [&](const FileRow& r) {
      return r.path.starts_with((root / "code/repo").string());
    }), "files of a repository come after all others");
    check(!found(db, "report", "report.txt"), "hidden folder is skipped");
    check(!found(db, "report", "report.js"), "node_modules is skipped");
    check(found(db, "notice-tools", "NOTICE-tools.txt"), "a folder named build-something is indexed");
    check(found(db, "resume elan", "Résumé Élan.pdf"), "accents are ignored in names");
    check(found(db, "RÉSUMÉ", "Résumé Élan.pdf"), "accented capitals match");
    check(found(db, "отчёт", "ОТЧЁТ за год.txt"), "Cyrillic names match without case");
    check(found(db, "strasse aeon", "Straße Æon.md"), "ß and Æ match ss and ae");
    check(!found(db, "generated-notice", "generated-notice.txt"), "a Ninja build folder is skipped");
    check(!found(db, "cargo-notice", "cargo-notice.txt"), "a folder with CACHEDIR.TAG is skipped");
    const auto has = [](const std::vector<FileRow>& rows, const std::string& name) {
      return std::ranges::any_of(rows, [&](const FileRow& r) { return r.name == name; });
    };
    check(has(db.queryNames("q", 50, FileKind::Pdf), "Quarterly Report.pdf"), "one letter with a kind matches a name start");
    check(found(db, "qu", "Quarterly Report.pdf"), "two letters match a name start");
    check(found(db, "re", "Quarterly Report.pdf"), "two letters match a word start");
    check(!found(db, "rt", "Quarterly Report.pdf"), "two letters inside a word do not match");
    check(found(db, "dwnhelp", "download-helper.sh"), "letters in order with gaps match");
    check(!found(db, "ownhelp", "download-helper.sh"), "a gapped match starts at a word start");
    check(found(db, "reprot", "report-draft.txt"), "a swapped pair of letters matches");
    check(found(db, "quaxterly", "Quarterly Report.pdf"), "a wrong letter matches");
    check(found(db, "dwonload", "download-helper.sh"), "a swapped pair matches inside a longer name");
    check(db.queryNames("zzqxwv", 50).empty(), "letters far from every name match nothing");
    check(found(db, "rpeort", "report-draft.txt"), "a swap of the second and third letters is one edit");
    check(!found(db, "rpoert", "report-draft.txt"), "two swaps in a short word are too many");
    check(found(db, "quart", "Quarterly Report.pdf"), "a root that is a git checkout is still indexed");

    // The launcher's kind filter: kind:<word> in the query line, alone = newest of that kind.
    QueryServer server(db, live, -1);
    const std::string pdfs = server.answer("query 20 kind:pdf");
    check(pdfs.find("Quarterly Report.pdf") != std::string::npos && pdfs.find("Résumé Élan.pdf") != std::string::npos
              && pdfs.find(".txt") == std::string::npos,
          "kind alone lists only that kind");
    const std::string pdfReport = server.answer("query 20 report kind:pdf");
    check(pdfReport.find("Quarterly Report.pdf") != std::string::npos && pdfReport.find("report-draft.txt") == std::string::npos
              && pdfReport.find("/Report\t") == std::string::npos,
          "kind filters a text query");
    check(server.answer("query 20 kind:folder notes").find("/notes\t") != std::string::npos, "kind:folder finds folders");
    check(server.answer("query 20 kind:nope report") == "\n", "an unknown kind answers nothing");
    const std::string repos = server.answer("query 20 kind:repo");
    check(repos.find((root / "code/repo").string() + "\t") != std::string::npos, "a folder holding .git is a repo");
    check(repos.find("/cached-repo\t") != std::string::npos, "a repo marker wins over a skip marker");
    check(repos.find("/target\t") == std::string::npos && repos.find("\td\t") == std::string::npos,
          "kind:repo lists only repos");
    check(server.answer("query 20 kind:folder repo").find((root / "code/repo").string() + "\t") != std::string::npos,
          "kind:folder still lists repos");
    const std::string repoByName = server.answer("query 20 cached-repo");
    check(repoByName.find("\tr\tn\n") != std::string::npos, "a repo found by name carries kind r");

    const std::string within = server.answer("within 20 " + (root / "code").string() + "\treport");
    check(within.find("/code/repo/secret-report.c\t") != std::string::npos && within.find("/Documents/") == std::string::npos,
          "a folder search finds files below it only");
    check(server.answer("within 20 " + (root / ".hidden").string() + "\treport") == "unindexed\n\n",
          "a folder outside the index says so");
    check(server.answer("within 20 " + (root / "code/repo-copy").string() + "\treport") == "unindexed\n\n",
          "a skipped folder says so");

    const auto rows = db.queryNames("report", 10);
    check(!rows.empty() && rows.front().name == "Report", "exact name ranks first");

    // The name of a deleted newest entry must not come back with the next add().
    const auto docs = db.idOf((root / "Documents").string());
    check(docs.has_value(), "folder id is found");
    const std::int64_t swap = db.add(*docs, "zz-swap-file.tmp", 1, 0, EntryType::File);
    db.removeTree(swap);
    const std::int64_t fresh = db.add(*docs, "zz-fresh-notes.txt", 2, 0, EntryType::File);
    db.update(fresh, 3, 0);
    check(db.queryNames("zz-swap", 10).empty(), "a removed name does not come back on id reuse");
    check(found(db, "zz-fresh", "zz-fresh-notes.txt"), "an entry added after a removal is found");
    // The live index and the content lanes may still hold the id of a removed entry, also while no names are loaded.
    db.releaseMemory();
    db.removeTree(fresh);
    check(db.add(*docs, "zz-other-notes.txt", 2, 0, EntryType::File) != fresh, "no id is given twice");
    check(!found(db, "zz-", "zz-fresh-notes.txt") && found(db, "zz-", "zz-other-notes.txt"),
          "a search after the memory was given back knows the changes made since");
    fs::remove(root / "Documents/report-draft.txt");
    db.removeTree((root / "Documents/report-draft.txt").string());
    check(!found(db, "draft", "report-draft.txt"), "removed file is gone");
    db.removeTree((root / "Documents").string());
    check(!found(db, "quart", "Quarterly Report.pdf"), "removed tree is gone");
  }

  // An index of another version, or of another home, is built again.
  {
    const fs::path file = root / "state/index.db";
    check(indexIsCurrent(file, root), "a fresh index is current");
    check(!indexIsCurrent(file, "/elsewhere"), "an index of another home is not current");
    sqlite3* raw = nullptr;
    sqlite3_open(file.c_str(), &raw);
    sqlite3_exec(raw, "PRAGMA user_version = 3;", nullptr, nullptr, nullptr);
    sqlite3_close(raw);
    { const IndexDb db(file); }
    check(!indexIsCurrent(file, root), "an index of an older version is not current, opened or not");
    check(!indexIsCurrent(root / "state/absent.db", root), "a missing index is not current");
  }

  // Two roots in one index, and which folders become roots.
  {
    const fs::path home = root / "top/home";
    touch(home / "letter-home.txt");
    touch(root / "top/data/letter-data.txt");
    {
      IndexDb bulk(root / "state/two.db", true);
      crawl(bulk, {home, root / "top/data"});
      bulk.finishBulk();
    }
    IndexDb db(root / "state/two.db");
    const auto letters = db.queryNames("letter", 10);
    check(letters.size() == 2 && letters[0].name == "letter-home.txt", "both roots are searched, home first");
    // A drive that comes or goes changes its own files only.
    const auto homeFile = db.idOf((home / "letter-home.txt").string());
    touch(root / "top/usb/letter-usb.txt");
    const std::vector<fs::path> now{home, root / "top/usb"};
    db.setRoots(now);
    LiveIndex live(db, now);
    live.sweep();
    check(found(db, "letter", "letter-usb.txt") && !found(db, "letter", "letter-data.txt"), "a new drive replaces the old");
    check(homeFile && db.idOf((home / "letter-home.txt").string()) == homeFile, "the home folder's rows stay");
    fs::create_symlink(root / "Documents", root / "top/link");
    const auto roots = searchRoots(home, root / "top").kept;
    check(roots.front() == home && std::ranges::count(roots, home) == 1, "home is the first root, once");
    check(std::ranges::none_of(roots, [](const fs::path& p) { return p.filename() == "link"; }), "a link is no root");
  }

  // The drives of a mount table: which are searched, and which come and go.
  {
    const fs::path top = root / "pc";
    std::ofstream table(root / "mounts");
    const auto mounted = [&](const char* source, const char* folder, const char* type) {
      fs::create_directories(top / folder);
      std::string field = (top / folder).string();
      for (std::size_t at = 0; (at = field.find(' ', at)) != std::string::npos;) {
        field.replace(at, 1, "\\040");
      }
      table << source << ' ' << field << ' ' << type << " rw 0 0\n";
    };
    mounted("/dev/sda2", "", "ext4");
    mounted("/dev/sdb1", "run/media/ann/My Stick", "vfat");
    mounted("/dev/sda3", "media/ann/Windows", "fuseblk");
    mounted("/dev/sdc1", "mnt/data", "ext4");
    mounted("/dev/sdd1", "media/backup", "ext4");
    mounted("/dev/sda2", "mnt/snapshots", "btrfs"); // the drive of "/" again
    mounted("/dev/sda1", "boot", "vfat");
    mounted("server:/share", "mnt/share", "nfs4");
    mounted("vault", "run/media/ann/vault", "fuse.gocryptfs");
    mounted("/dev/loop0", "run/media/ann/image", "iso9660");
    mounted("/dev/mapper/luks-1c", "run/media/ann/secret", "ext4");
    table.close();
    const SearchRoots drives = mountedDrives(top, root / "mounts");
    const std::vector<fs::path> opened{top / "media/ann/Windows", top / "run/media/ann/My Stick"};
    const std::vector<fs::path> kept{top / "media/backup", top / "mnt/data"};
    check(drives.opened == opened, "drives opened from Files, and no vault, disk image or encrypted drive");
    check(drives.kept == kept, "drives mounted for everyone, and no network share or second mount of a drive");
  }

  // A second system's partition: its users' files, not its programs.
  {
    const fs::path windows = root / "windows";
    touch(windows / "Windows/System32/driver-win.txt");
    touch(windows / "Program Files/app/readme-win.txt");
    touch(windows / "Users/Ann/NTUSER.DAT");
    touch(windows / "Users/Ann/AppData/Local/cache-win.txt");
    touch(windows / "Users/Ann/Documents/letter-win.txt");
    touch(windows / "$RECYCLE.BIN/S-1/deleted-win.txt");
    const fs::path other = root / "other";
    touch(other / "etc/fstab");
    touch(other / "usr/bin/tool-win.txt");
    touch(other / "home/ann/usr/notes-win.txt");
    {
      IndexDb bulk(root / "state/systems.db", true);
      crawl(bulk, {windows, other});
      bulk.finishBulk();
    }
    const IndexDb db(root / "state/systems.db");
    check(found(db, "win", "letter-win.txt") && found(db, "win", "notes-win.txt"), "the files of its users are found");
    check(!found(db, "win", "driver-win.txt") && !found(db, "win", "readme-win.txt") && !found(db, "win", "tool-win.txt"),
          "its programs are not");
    check(!found(db, "win", "cache-win.txt") && !found(db, "win", "deleted-win.txt"), "nor program data and deleted files");
  }

  // The content worker writes while a transaction that began with a read is open: the write in it is not lost.
  {
    touch(root / "both/one.txt");
    {
      IndexDb bulk(root / "state/both.db", true);
      crawl(bulk, {root / "both"});
      bulk.finishBulk();
    }
    IndexDb db(root / "state/both.db");
    const auto folder = db.idOf((root / "both").string());
    const auto file = db.idOf((root / "both/one.txt").string());
    check(folder && file, "both rows are there");
    db.begin();
    check(db.children(*folder).size() == 1, "the transaction reads");
    std::thread worker([&] { IndexDb(root / "state/both.db").storeContent(*file, 1, "text"); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    db.add(*folder, "two.txt", 1, 0, EntryType::File);
    db.commit();
    worker.join();
    check(db.idOf((root / "both/two.txt").string()).has_value(), "a write after another connection's is kept");
    check(db.hasContent((root / "both/one.txt").string()), "and so is the other's");
  }

  contentTasksFollowTheFiles(root / "state/tasks.db");
  queryServerOutOfDescriptors(root / "server");

  // A file that was being read when the program ended is read once more, and not a third time.
  {
    const fs::path file = root / "state/interrupted.db";
    std::int64_t id = 0;
    const auto listed = [&](const IndexDb& db) { return db.contentTasks(-1).size() == 1 && db.needsContent(id, 5); };
    {
      IndexDb db(file);
      id = db.add(db.add(0, "/home", 0, 0, EntryType::Folder), "long.pdf", 5, 1, EntryType::File);
      db.markExtracting(id, 5);
      check(db.contentTasks(-1).empty(), "a file being read is off the list");
    }
    {
      IndexDb db(file);
      db.failInterrupted();
      check(listed(db), "a file whose reading was cut off is read again");
      db.markExtracting(id, 5);
    }
    IndexDb db(file);
    db.failInterrupted();
    check(db.contentTasks(-1).empty(), "a file cut off twice is not read a third time");
    db.update(id, 6, 1);
    check(db.needsContent(id, 6), "but it is after a change");
  }

  // A page overwritten in the middle is damage; a lock or a full disk is not.
  {
    const fs::path file = root / "state/damaged.db";
    {
      IndexDb bulk(file, true);
      const std::int64_t home = bulk.add(0, "/home", 0, 0, EntryType::Folder);
      bulk.begin();
      for (int i = 0; i < 5000; ++i) {
        bulk.insert(home + 1 + i, home, "page-filler-" + std::to_string(i), 1, 1, EntryType::File);
      }
      check(bulk.commit() && bulk.finishBulk(), "a full index is built");
    }
    {
      IndexDb db(file);
      sqlite3* other = nullptr;
      sqlite3_open(file.c_str(), &other);
      sqlite3_exec(other, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
      db.begin();
      db.update(2, 7, 7);
      check(!db.commit(), "a write behind a lock says that it failed");
      sqlite3_close(other);
      // Past the end of every file, as when the disk is full.
      std::signal(SIGXFSZ, SIG_IGN);
      rlimit before{};
      getrlimit(RLIMIT_FSIZE, &before);
      const rlimit none{.rlim_cur = 0, .rlim_max = before.rlim_max};
      setrlimit(RLIMIT_FSIZE, &none);
      db.begin();
      db.add(1, "not-kept.txt", 1, 1, EntryType::File);
      check(!db.commit(), "a write to a full disk says that it failed");
      setrlimit(RLIMIT_FSIZE, &before);
      check(!db.damaged() && !found(db, "not-kept", "not-kept.txt"), "neither is damage, and nothing is half kept");
    }
    {
      const auto size = fs::file_size(file);
      std::fstream raw(file, std::ios::in | std::ios::out | std::ios::binary);
      raw.seekp(static_cast<std::streamoff>(size / 2));
      raw << std::string(8192, '\xff');
    }
    check(indexIsCurrent(file, "/home"), "the first pages look fine");
    const IndexDb db(file);
    db.loadNames();
    check(db.damaged(), "damage is noticed");
  }

  // The content worker pauses only for a discharging battery under the limit.
  const fs::path supplies = root / "power_supply";
  const auto supply = [&](const char* name, const char* type, const char* status, const char* capacity) {
    fs::create_directories(supplies / name);
    std::ofstream(supplies / name / "type") << type << "\n";
    std::ofstream(supplies / name / "status") << status << "\n";
    std::ofstream(supplies / name / "capacity") << capacity << "\n";
  };
  supply("AC", "Mains", "Unknown", "0");
  supply("BAT0", "Battery", "Charging", "10");
  check(!batteryLow(20, supplies), "a charging battery does not pause");
  supply("BAT0", "Battery", "Discharging", "35");
  check(!batteryLow(20, supplies), "a discharging battery above the limit does not pause");
  supply("BAT0", "Battery", "Discharging", "12");
  check(batteryLow(20, supplies), "a discharging battery below the limit pauses");

  // The line a file matched by its text: the one with the most words, matched as the index matches them.
  const std::string text = "Minutes\nThe budget was late.\r\nCafé budget for spring: 12 €\nbudget\n";
  check(passage(text, "budget") == "The budget was late.", "the first line with the word");
  check(passage(text, "BUDGET spring") == "Café budget for spring: 12 €", "the line with more of the words");
  check(passage(text, "cafe") == "Café budget for spring: 12 €", "a line matches without accents");
  check(passage(text, "bud").empty() == false && passage(text, "bud spring").contains("spring"), "the last word is a prefix");
  check(passage(text, "bud lat") == "The budget was late.", "only the last word is");
  check(passage(text, "dget").empty() && passage(text, "").empty() && passage("", "budget").empty(), "no line, no text");
  check(passage("he said “budget” twice", "budget") == "he said “budget” twice", "a quoted word matches");
  check(passage("a\tbudget \x01  row", "budget") == "a budget row", "control characters and tabs become one space");
  std::string paragraph;
  for (int i = 0; i < 60; ++i) {
    paragraph += "wörter ";
  }
  const std::string cut = passage(paragraph + "budget " + paragraph, "budget");
  check(cut.starts_with("…wörter ") && cut.ends_with("…") && cut.contains(" budget "), "a long line is cut around the match");
  check(cut.size() <= kMaxPassage + 8, "the cut line is short");
  check(passage(std::string(500, 'x') + "é budget", "budget").ends_with("budget"), "a line with no space to cut at");
  const std::string solid = passage("budget" + std::string(100, 'x') + std::string(300, '\xC3') , "budg");
  check(solid.starts_with("budget"), "a line that is one word");

  ownFilesOfAKind(root / "ownFiles");

  fs::remove_all(root);
  std::printf(g_failures == 0 ? "PASS\n" : "%d failures\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
