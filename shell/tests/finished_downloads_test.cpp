#include "shell/live_activity/finished_downloads.h"
#include "tests/test_main.h"

#include <cstdio>

namespace {

  int failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  }

} // namespace

TEST_MAIN(finished_downloads) {
  using Event = DirectoryWatcher::Event;
  FinishedDownloads downloads;

  // Chrome: a partial name, then the real one.
  expect(!downloads.on(Event::Created, "a.zip.crdownload", ""), "a download that starts counts as finished");
  expect(!downloads.on(Event::Written, "a.zip.crdownload", ""), "a partial file counts as finished");
  expect(downloads.on(Event::Renamed, "a.zip.crdownload", "a.zip") == "a.zip", "Chrome's rename finishes nothing");

  // Firefox: holds the name with an empty file, closes it, writes a .part and renames that over it.
  expect(!downloads.on(Event::Created, "b.pdf", ""), "the held name counts as finished");
  expect(downloads.on(Event::Written, "b.pdf", "") == "b.pdf", "a file closed after it was created is not reported");
  expect(!downloads.on(Event::Created, "b.pdf.part", ""), "a .part counts as finished");
  expect(downloads.on(Event::Renamed, "b.pdf.part", "b.pdf") == "b.pdf", "Firefox's rename finishes nothing");

  // Moved in, or edited later: only the first is a download.
  expect(downloads.on(Event::MovedIn, "c.png", "") == "c.png", "a file moved in is not reported");
  expect(!downloads.on(Event::Written, "c.png", ""), "an edit counts as a download");
  expect(!downloads.on(Event::Renamed, "c.png", "d.png"), "a rename by the user counts as a download");
  expect(!downloads.on(Event::MovedIn, ".hidden", ""), "a hidden file counts as a download");

  if (failures == 0) {
    std::puts("finished_downloads: ok");
  }
  return failures == 0 ? 0 : 1;
}
