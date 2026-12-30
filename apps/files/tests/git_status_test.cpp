#include "git_status.h"
#include "tests/test_main.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using git_status::Mark;

namespace {
  int g_failures = 0;
  void expect(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++g_failures;
    }
  }
  std::string records(std::initializer_list<const char*> lines) {
    std::string out;
    for (const char* line : lines) {
      out += line;
      out += '\0';
    }
    return out;
  }
  void write(const fs::path& file, const char* text) { std::ofstream(file) << text; }
  bool git(const fs::path& folder, const std::string& args) {
    return std::system(("git -C '" + folder.string() + "' -c user.name=t -c user.email=t@t " + args + " >/dev/null 2>&1").c_str()) == 0;
  }
} // namespace

TEST_MAIN(git_status) {
  const std::string oid(40, '0');
  const std::string one = "1 .M N... 100644 100644 100644 " + oid + " " + oid + " ";
  const std::string text = records({"# branch.oid 1", "# branch.head main", (one + "src/deep/a file.txt").c_str(),
                                    ("1 A. N... 000000 100644 100644 " + oid + " " + oid + " src/staged.txt").c_str(),
                                    ("2 R. N... 100644 100644 100644 " + oid + " " + oid + " R100 src/new name").c_str(), "src/old name",
                                    ("u UU N... 100644 100644 100644 100644 " + oid + " " + oid + " " + oid + " src/deep/both.txt").c_str(),
                                    "? src/fresh/", "? top.txt"});
  const auto status = git_status::parse(text, "src/");
  expect(status.branch == "main", "the branch");
  expect(status.marks.at("deep/a file.txt") == Mark::Changed, "a changed file, with a space in its name");
  expect(status.marks.at("deep/both.txt") == Mark::Conflict, "a conflict");
  expect(status.marks.at("deep") == Mark::Conflict, "a folder has the strongest mark of what is in it");
  expect(status.marks.at("staged.txt") == Mark::New, "an added file is new");
  expect(status.marks.at("fresh") == Mark::New, "a new folder");
  expect(status.marks.at("new name") == Mark::Changed && !status.marks.contains("old name"), "a rename marks the new name");
  expect(!status.marks.contains("top.txt") && !status.marks.contains("../top.txt"), "nothing from outside the folder");
  expect(status.added == 2 && status.changed == 2 && status.conflicts == 1, "the counts");
  expect(!status.untracked, "a folder git knows");
  expect(git_status::parse(records({"# branch.head (detached)", "? src/fresh/"}), "src/fresh/in/").untracked, "a folder inside a new one");
  expect(git_status::parse(records({"# branch.head (detached)"}), "").branch.empty(), "no branch");

  char dir[] = "/tmp/git-status-XXXXXX";
  const fs::path root = ::mkdtemp(dir);
  ::setenv("HOME", root.c_str(), 1);
  ::setenv("GIT_CONFIG_NOSYSTEM", "1", 1);
  fs::create_directories(root / "plain");
  expect(!git_status::read(root / "plain").has_value(), "a folder in no repository");
  const fs::path repo = root / "repo";
  fs::create_directories(repo / "sub");
  if (git(root, "init -b main repo")) {
    write(repo / "a.txt", "one\n");
    write(repo / "sub/b.txt", "one\n");
    expect(git(repo, "add ."), "git add");
    expect(git(repo, "commit -m first"), "git commit");
    // A repository from elsewhere: its config names a program for each file git has to look into.
    write(repo / ".gitattributes", "* filter=theirs\n");
    expect(git(repo, "config filter.theirs.clean 'touch \"" + (root / "ran").string() + "\"; cat'"), "git config");
    expect(git(repo, "config filter.theirs.required true"), "git config");
    expect(git(repo, "config core.fsmonitor 'touch \"" + (root / "ran").string() + "\"'"), "git config");
    write(repo / "a.txt", "two\n");
    write(repo / "sub/new.txt", "x\n");
    const auto top = git_status::read(repo);
    expect(top.has_value() && top->branch == "main", "the repository's top");
    expect(top.has_value() && top->marks.at("a.txt") == Mark::Changed && top->marks.at("sub") == Mark::Changed, "marks at the top");
    const auto sub = git_status::read(repo / "sub");
    expect(sub.has_value() && sub->marks.size() == 1 && sub->marks.at("new.txt") == Mark::New, "marks below the top");
    expect(sub.has_value() && fs::equivalent(sub->gitDir, repo / ".git"), "the git folder");
    expect(!fs::exists(root / "ran"), "a look at a repository runs none of the programs its config names");
    expect(git(repo, "config 'filter.a=b.clean' 'true'"), "git config");
    expect(!git_status::read(repo).has_value(), "a filter that cannot be switched off: no status");
  } else {
    std::fprintf(stderr, "git is missing: only the parser was tested\n");
  }
  fs::remove_all(root);
  return g_failures == 0 ? 0 : 1;
}
