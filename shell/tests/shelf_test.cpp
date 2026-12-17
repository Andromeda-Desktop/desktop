#include "shell/shelf/held_files.h"
#include "platform/drop_target.h"
#include "tests/test_check.h"

#include <filesystem>
#include <fstream>
#include <sys/wait.h>
#include <unistd.h>

int main() {
  using namespace shelf;
  namespace fs = std::filesystem;
  TEST_CHECK(needsPayload("# browser\r\nhttps://example.com/image.png\r\n"));
  TEST_CHECK(!needsPayload("file:///tmp/local\r\nhttps://example.com/image.png\r\n"));
  TEST_CHECK(!needsPayload("file:///tmp/missing\r\n"));
  TEST_CHECK(!needsPayload("# no files\r\n"));
  HeldFiles files;
  TEST_CHECK(files.park({"/a", "/b", "/c"}, 1).empty());
  TEST_CHECK(files.uris(files.ids()) == "file:///a\r\nfile:///b\r\nfile:///c\r\n");
  for (auto [dropped, alt, performed, finished, action] : {
       std::tuple{true, true, true, true, DropCopy}, {false, false, true, true, DropMove},
       {true, false, false, true, DropCopy}, {true, false, true, false, DropCopy},
       {true, false, true, true, DropAsk}, {true, false, true, true, DropNone}}) {
    Transfer t{files.ids(), 9};
    t.release(9, dropped, alt);
    TEST_CHECK(t.finish(files, performed, finished, action, 2).empty());
    TEST_CHECK(files.entries().size() == 3);
  }
  Transfer stale{files.ids(), 33};
  stale.release(32, true, false);
  TEST_CHECK(stale.finish(files, true, true, DropCopy, 2).empty());
  Transfer out{{files.ids()[1]}, 4};
  out.release(4, true, false);
  TEST_CHECK(files.entries().size() == 3);
  const auto undo = out.finish(files, true, true, DropMove, 2);
  TEST_CHECK(files.entries().size() == 2 && !files.has("/b"));
  files.restore(undo);
  TEST_CHECK(files.entries().size() == 3 && files.entries()[1].path == "/b");
  Transfer concurrent{files.ids(), 10};
  concurrent.release(10, true, false);
  TEST_CHECK(files.park({"/b"}, 3).empty());
  TEST_CHECK(concurrent.finish(files, true, true, DropCopy, 4).size() == 2);
  TEST_CHECK(files.entries().size() == 1 && files.has("/b"));
  for (int i = 0; i < 199; ++i) TEST_CHECK(files.park({"/doc" + std::to_string(i)}, 5).empty());
  TEST_CHECK(files.park({"/last"}, 6) == Paths{"/b"});
  TEST_CHECK(files.entries().size() == 200);
  TEST_CHECK(files.park({"/doc0", "/new", "/doc0"}, 7) == Paths{"/doc1"});
  TEST_CHECK(files.entries()[0].path == "/doc0" && files.entries()[1].path == "/new");
  TEST_CHECK(files.entries().size() == 200);
  TEST_CHECK(!validPath("../foo") && !validPath("/a/../bad"));
  HeldFiles renamed;
  TEST_CHECK(renamed.park({"/docs/a", "/docs/b", "/docs/c"}, 3).empty());
  const auto earlier = renamed.ids();
  TEST_CHECK(!renamed.renamed("/docs/a", "/elsewhere/a"));
  TEST_CHECK(renamed.renamed("/docs/a", "/docs/b"));
  TEST_CHECK(renamed.entries().size() == 2 && renamed.entries()[0].path == "/docs/b");
  TEST_CHECK(renamed.remove({earlier.front()}, 6).empty());
  char tmp[] = "/tmp/shelf-test-XXXXXX";
  TEST_CHECK(::mkdtemp(tmp));
  const fs::path root = tmp;
  const auto capture = importData(root, "text/plain", "park me", 7);
  TEST_CHECK(capture && fs::file_size(capture->path) == 7);
  TEST_CHECK(!importData(root, "text/html", "body", 7));
  TEST_CHECK(!importData(root, "text/plain", std::string(4 * 1024 * 1024 + 1, 'a'), 7));
  files.keep(*capture, 7);
  TEST_CHECK(files.park({capture->path}, 7).size() == 1);
  TEST_CHECK(files.captures()[0].expires == 0);
  auto dropped = files.remove({files.entries()[0].id}, 8);
  TEST_CHECK(files.nextExpiry() == 8 + kRetention);
  TEST_CHECK(purge(root, files.captures(), 8 + kRetention - 1).empty());
  const auto staleExpiry = files.captures();
  TEST_CHECK(files.restore(dropped) == 1);
  TEST_CHECK(purge(root, staleExpiry, 9 + kRetention).empty() && fs::exists(capture->path));
  TEST_CHECK(!files.nextExpiry());
  TEST_CHECK(purge(root, files.captures(), 9 + kRetention).empty());
  std::ofstream(root / "state") << files.encode();
  auto again = HeldFiles::read(root / "state", root);
  TEST_CHECK(again.encode() == files.encode());
  const auto olderUndo = again.remove({again.entries()[0].id}, 10);
  TEST_CHECK(olderUndo.size() == 1);
  auto gone = purge(root, again.captures(), 10 + kRetention);
  TEST_CHECK(gone.size() == 1 && !fs::exists(capture->path));
  TEST_CHECK(again.restore(olderUndo) == 0);
  TEST_CHECK(again.park({capture->path}, 11 + kRetention).empty() && !again.has(capture->path));
  again.forget(gone);
  TEST_CHECK(again.restore(olderUndo) == 0);
  TEST_CHECK(again.captures().empty() && !again.nextExpiry());
  const auto victim = root / "keep";
  std::ofstream(victim) << "user file";
  fs::create_symlink(victim, capture->path);
  (void)purge(root, {{capture->path, capture->device, capture->inode, 99}}, 100);
  TEST_CHECK(fs::is_symlink(capture->path) && fs::exists(victim));
  const auto storage = root / "recovery";
  const auto config = root / "recovery.json";
  const auto staging = storage / ".andromeda-pending";
  auto confirmed = importData(storage, "text/plain", "manifest accepted", 15);
  TEST_CHECK(confirmed);
  HeldFiles committed;
  committed.keep(*confirmed, 15);
  (void)committed.park({confirmed->path}, 15);
  std::ofstream(config) << committed.encode();
  const pid_t child = ::fork();
  TEST_CHECK(child >= 0);
  if (child == 0) {
    // Skip destructor/exit handlers: the bytes are present but no manifest write happened.
    ::_exit(importData(storage, "text/plain", "no manifest", 16) ? 0 : 1);
  }
  int childStatus = 0;
  TEST_CHECK(::waitpid(child, &childStatus, 0) == child && WIFEXITED(childStatus) && WEXITSTATUS(childStatus) == 0);
  TEST_CHECK(std::distance(fs::directory_iterator(staging), fs::directory_iterator{}) == 2);
  auto replaced = importData(storage, "text/plain", "old payload", 17);
  TEST_CHECK(replaced);
  fs::remove(replaced->path);
  std::ofstream(replaced->path) << "replacement";
  const auto external = storage / "Shelf-unrelated.txt";
  std::ofstream(external) << "unrelated";
  bool trusted = false;
  auto committedAgain = HeldFiles::read(config, storage, &trusted);
  TEST_CHECK(trusted);
  recoverImports(storage, committedAgain);
  // Still-locking imports cannot be swept by another Shell.
  TEST_CHECK(std::distance(fs::directory_iterator(staging), fs::directory_iterator{}) == 2);
  confirmed->pending.reset();
  replaced->pending.reset();
  recoverImports(storage, committedAgain);
  TEST_CHECK(fs::exists(confirmed->path) && fs::file_size(confirmed->path) == 17);
  TEST_CHECK(fs::file_size(replaced->path) == 11 && fs::file_size(external) == 9);
  TEST_CHECK(fs::is_empty(staging));
  TEST_CHECK(std::distance(fs::directory_iterator(storage), fs::directory_iterator{}) == 4);

  const auto settled = importData(storage, "text/plain", "keep after receipt", 18);
  TEST_CHECK(settled && settleImport(storage, *settled));
  TEST_CHECK(fs::exists(settled->path) && fs::is_empty(staging));
  std::ofstream(config) << "not a manifest";
  (void)HeldFiles::read(config, storage, &trusted);
  TEST_CHECK(!trusted);
  fs::remove(config);
  (void)HeldFiles::read(config, storage, &trusted);
  TEST_CHECK(trusted);
  fs::remove_all(root);
}
