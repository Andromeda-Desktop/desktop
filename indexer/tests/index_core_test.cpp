// Crawl a temp tree and check what name search finds: skip rules, short queries, ranking, re-crawl after delete.
#include "content_worker.h"
#include "crawler.h"
#include "index_db.h"
#include "passage.h"
#include "query_server.h"

#include <sqlite3.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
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

  {
    IndexDb db(root / "state/index.db", true);
    check(db.ok(), "database opens");
    crawl(db, root);
    const auto folder = (root / "Documents").string();
    const auto report = db.idOf(folder + "/Quarterly Report.pdf");
    check(report.has_value(), "indexed report");
    if (report) db.update(*report, 9000000000000000000LL, 10);
    const auto newest = db.newestFiles(folder, 1);
    check(newest.size() == 1 && newest.front().name == "Quarterly Report.pdf", "most recent direct file");
    const auto direct = db.newestFiles(folder, 100);
    check(std::ranges::all_of(direct, [&](const FileRow& row) {
      return row.type == EntryType::File && fs::path(row.path).parent_path() == folder && !row.name.starts_with('.');
    }), "exclude subfolders and hidden entries");
    check(db.newestFiles(folder + "/absent", 100).empty(), "no fallback to other folders");
    QueryServer shelf(db, -1);
    check(shelf.answer("newest 1 " + folder).starts_with(folder + "/Quarterly Report.pdf\t"), "folder query over IPC");

    check(found(db, "report", "Quarterly Report.pdf"), "substring match, case-insensitive");
    check(found(db, "quart", "Quarterly Report.pdf"), "name prefix");
    check(!found(db, "report", "secret-report.c"), "folder with .git is skipped");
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
    const QueryServer server(db, -1);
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

    const auto rows = db.queryNames("report", 10);
    check(!rows.empty() && rows.front().name == "Report", "exact name ranks first");

    // A deleted newest entry frees its id for the next add(); the old name must not come back with it.
    const auto docs = db.idOf((root / "Documents").string());
    check(docs.has_value(), "folder id is found");
    const std::int64_t swap = db.add(*docs, "zz-swap-file.tmp", 1, 0, EntryType::File);
    db.removeTree(swap);
    const std::int64_t fresh = db.add(*docs, "zz-fresh-notes.txt", 2, 0, EntryType::File);
    db.update(fresh, 3, 0);
    check(db.queryNames("zz-swap", 10).empty(), "a removed name does not come back on id reuse");
    check(found(db, "zz-fresh", "zz-fresh-notes.txt"), "an entry added after a removal is found");
    fs::remove(root / "Documents/report-draft.txt");
    db.removeTree((root / "Documents/report-draft.txt").string());
    check(!found(db, "draft", "report-draft.txt"), "removed file is gone");
    db.removeTree((root / "Documents").string());
    check(!found(db, "quart", "Quarterly Report.pdf"), "removed tree is gone");
  }

  // An index written before repos had their own type (version 2) marks them on open.
  {
    sqlite3* raw = nullptr;
    sqlite3_open((root / "state/index.db").c_str(), &raw);
    sqlite3_exec(raw, "UPDATE files SET is_dir = 1 WHERE is_dir = 2; PRAGMA user_version = 2;", nullptr, nullptr, nullptr);
    sqlite3_close(raw);
    const IndexDb db(root / "state/index.db");
    const auto repos = db.queryNames("repo", 50, FileKind::Repo);
    check(std::ranges::any_of(repos, [](const FileRow& r) { return r.name == "repo" && r.type == EntryType::Repo; }),
          "an old index marks its repos on open");
    check(std::ranges::none_of(db.queryNames("code", 50, FileKind::Repo), [](const FileRow& r) { return r.name == "code"; }),
          "a folder with rows below it is not a repo");
  }

  // A root that is a checkout with only hidden entries has no rows below it, and is still no repo after the upgrade.
  {
    const fs::path dots = root / "dotfiles";
    touch(dots / ".git/HEAD");
    touch(dots / ".bashrc");
    {
      IndexDb bulk(root / "state/dots.db", true);
      crawl(bulk, dots);
      bulk.finishBulk();
    }
    sqlite3* raw = nullptr;
    sqlite3_open((root / "state/dots.db").c_str(), &raw);
    sqlite3_exec(raw, "PRAGMA user_version = 2;", nullptr, nullptr, nullptr);
    sqlite3_close(raw);
    const IndexDb db(root / "state/dots.db");
    check(db.queryNames("dotfiles", 50, FileKind::Repo).empty(), "the root is no repo after the upgrade");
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

  fs::remove_all(root);
  std::printf(g_failures == 0 ? "PASS\n" : "%d failures\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
