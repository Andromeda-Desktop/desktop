#include "shell/shelf/held_files.h"
#include "platform/drop_target.h"
#include "tests/test_check.h"

#include <filesystem>
#include <fstream>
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
  files.restore(dropped);
  TEST_CHECK(!files.nextExpiry());
  TEST_CHECK(purge(root, files.captures(), 9 + kRetention).empty());
  std::ofstream(root / "state") << files.encode();
  auto again = HeldFiles::read(root / "state", root);
  TEST_CHECK(again.encode() == files.encode());
  TEST_CHECK(again.remove({again.entries()[0].id}, 10).size() == 1);
  auto gone = purge(root, again.captures(), 10 + kRetention);
  TEST_CHECK(gone.size() == 1 && !fs::exists(capture->path));
  again.forget(gone);
  TEST_CHECK(again.captures().empty() && !again.nextExpiry());
  const auto victim = root / "keep";
  std::ofstream(victim) << "user file";
  fs::create_symlink(victim, capture->path);
  (void)purge(root, {{capture->path, capture->device, capture->inode, 99}}, 100);
  TEST_CHECK(fs::is_symlink(capture->path) && fs::exists(victim));
  fs::remove_all(root);
}
