#include "annotations.h"
#include "protocols/async_file_writer.h"
#include "unsaved_changes.h"

#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <print>
#include <string>
#include <unistd.h>

// What a Viewer leaves on disk is what the next one finds, wherever the first one ended.
namespace fs = std::filesystem;
namespace op = preview::op;
using Sent = preview::HelperClient::Sent;
using viewer::UnsavedChanges;

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "unsaved_changes_test: {}", what);
      ++g_failures;
    }
  }

  std::mutex g_mutex;
  std::condition_variable g_posted;
  std::deque<std::function<void()>> g_main;

  // Runs the main loop until the file operations so far are done.
  void settle() {
    bool done = false;
    andromeda::runFileOpAsync([] { return true; }, [&](bool) { done = true; });
    while (!done) {
      std::unique_lock lock(g_mutex);
      g_posted.wait(lock, [] { return !g_main.empty(); });
      const auto next = std::move(g_main.front());
      g_main.pop_front();
      lock.unlock();
      next();
    }
  }

  std::unique_ptr<UnsavedChanges::Found> find(UnsavedChanges& changes) {
    std::unique_ptr<UnsavedChanges::Found> out;
    changes.find([&](std::unique_ptr<UnsavedChanges::Found> found) { out = std::move(found); });
    settle();
    return out;
  }

  std::string text(int fd) {
    std::string out(4096, '\0');
    const ssize_t n = pread(fd, out.data(), out.size(), 0);
    out.resize(n < 0 ? 0 : static_cast<std::size_t>(n));
    return out;
  }

  Sent mark(std::uint32_t page, const std::string& words) {
    return {.msg = {.op = op::AnnotAdd, .a = page, .b = 5, .c = 0xffcc00}, .payload = {},
            .fd = std::make_shared<preview::SharedFd>(viewer::annot::sealedMemfd({words.begin(), words.end()}))};
  }

  Sent moved(std::uint32_t id) { return {.msg = {.op = op::AnnotPlace, .b = id}, .payload = {1, 2, 3, 4}, .fd = nullptr}; }
} // namespace

int main() {
  std::string base = (fs::temp_directory_path() / "unsaved-XXXXXX").string();
  if (mkdtemp(base.data()) == nullptr) {
    return EXIT_FAILURE;
  }
  andromeda::setFileWriteDonePoster([](std::function<void()> run) {
    const std::scoped_lock lock(g_mutex);
    g_main.push_back(std::move(run));
    g_posted.notify_one();
  });
  const fs::path all = fs::path(base) / "state" / "unsaved";
  const fs::path folder = all / "one";
  const fs::path pdf = fs::path(base) / "Trail.pdf";
  std::ofstream(pdf) << "the document";
  const int document = open(pdf.c_str(), O_RDONLY | O_CLOEXEC);
  const UnsavedChanges::State state{.path = pdf.string(), .savedDepth = 0, .file = viewer::FileId::read(pdf)};

  {
    UnsavedChanges first(folder);
    expect(find(first) == nullptr, "nothing is found where nothing was kept");
    settle();
    expect(!fs::exists(all), "a document that is only read leaves nothing");
    first.keep(state, document, {mark(0, "one")}, true);
    first.keep(state, document, {moved(7), mark(1, "")}, false);
    settle();
    UnsavedChanges second(folder);
    expect(find(second) == nullptr, "a document open in another Viewer is not brought back here");
    expect(UnsavedChanges::waiting(all).empty(), "nor does it wait");
  }
  settle();

  // The file is replaced by another one meanwhile: the copy is of the one that was open.
  std::ofstream(pdf) << "another one";
  expect(UnsavedChanges::waiting(all) == std::vector{pdf}, "the document waits");
  {
    UnsavedChanges next(folder);
    const auto found = find(next);
    expect(found != nullptr, "the next Viewer finds them");
    if (found) {
      expect(found->state == state && !found->tried, "with what the file held");
      expect(text(found->document->fd()) == "the document", "and the document as it was");
      expect(found->changes.size() == 3, "every change");
      expect(found->changes.size() == 3 && found->changes[0].msg.op == op::AnnotAdd && text(found->changes[0].fd->get()) == "one" &&
                 found->changes[1].msg.b == 7 && found->changes[1].payload == std::vector<std::uint8_t>{1, 2, 3, 4} && found->changes[1].fd == nullptr &&
                 found->changes[2].msg.a == 1 && found->changes[2].fd != nullptr && text(found->changes[2].fd->get()).empty(),
             "in order and whole");
    }
    next.trying();
  }
  settle();
  expect(UnsavedChanges::waiting(all).empty(), "what ended a Viewer does not open by itself");
  {
    UnsavedChanges again(folder);
    const auto found = find(again);
    expect(found != nullptr && found->tried, "it is known that they were tried");
    again.keep({.path = pdf.string(), .savedDepth = std::nullopt, .file = std::nullopt}, document, {mark(0, "one"), mark(0, "two")}, true);
  }
  settle();

  // Cut off in the middle of a change.
  fs::resize_file(folder / "changes", fs::file_size(folder / "changes") - 1);
  {
    UnsavedChanges cut(folder);
    const auto found = find(cut);
    expect(found != nullptr && !found->tried && found->changes.size() == 1 && !found->state.savedDepth && !found->state.file, "the whole ones are left");
    cut.forget();
    settle();
    expect(find(cut) == nullptr, "what was saved is not found");
    cut.keep(state, document, {mark(0, "three")}, true);
    settle();
    expect(find(cut) != nullptr, "a change after a save is kept again");
    cut.forget();
  }
  settle();
  expect(!fs::exists(folder), "nothing is left after a save");

  {
    UnsavedChanges gone(folder);
    gone.keep(state, document, {mark(0, "one")}, true);
  }
  settle();
  fs::remove(pdf);
  expect(UnsavedChanges::waiting(all).empty() && fs::exists(folder), "a document that is not there keeps its changes");
  fs::last_write_time(folder / "changes", fs::file_time_type::clock::now() - std::chrono::hours(24 * 31));
  expect(UnsavedChanges::waiting(all).empty() && !fs::exists(folder), "for a month");

  std::ofstream(pdf) << "the document";
  {
    std::ofstream(all.parent_path() / "file") << "";
    UnsavedChanges nowhere(all.parent_path() / "file" / "one");
    nowhere.keep(state, document, {mark(0, "one")}, true);
    nowhere.keep(state, document, {mark(0, "two")}, false);
    settle();
    expect(find(nowhere) == nullptr, "a folder that cannot be made does no harm");
  }

  const std::string mounts = "36 35 0:52 / /home/a/Vaults/Tax rw,nosuid shared:1 - fuse.gocryptfs /home/a/.v rw\n"
                             "37 35 0:53 / /mnt/usb rw - fuse.ntfs-3g /dev/sdb1 rw\n38 35 8:2 / /home rw - ext4 /dev/sda2 rw\n";
  expect(viewer::isVault(mounts, "0:52"), "a vault");
  expect(!viewer::isVault(mounts, "0:53") && !viewer::isVault(mounts, "8:2") && !viewer::isVault(mounts, "9:9"), "a drive is none");

  close(document);
  andromeda::setFileWriteDonePoster({});
  fs::remove_all(base);
  if (g_failures == 0) {
    std::println("unsaved_changes_test: all passed");
  }
  return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
