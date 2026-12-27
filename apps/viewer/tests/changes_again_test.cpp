#include "annotations.h"
#include "marks.h"
#include "opened_file.h"
#include "protocols/async_file_writer.h"
#include "unsaved_changes.h"

#include <algorithm>
#include <cairo-pdf.h>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <print>
#include <semaphore>
#include <string>
#include <sys/mman.h>
#include <unistd.h>

// The real helper on a real PDF: what a person changed is there again after the helper, or the Viewer, was killed.
namespace fs = std::filesystem;
namespace op = preview::op;
using Client = preview::HelperClient;

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "changes_again_test: {}", what);
      ++g_failures;
    }
  }

  void writePdf(const fs::path& path, const char* text) {
    cairo_surface_t* surface = cairo_pdf_surface_create(path.c_str(), 300, 400);
    cairo_t* cr = cairo_create(surface);
    for (int page = 0; page < 2; ++page) {
      cairo_move_to(cr, 40, 60);
      cairo_show_text(cr, text);
      cairo_show_page(cr);
    }
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
  }

  void killHelpers() {
    std::ifstream in("/proc/self/task/" + std::to_string(getpid()) + "/children");
    for (std::istream_iterator<pid_t> it(in), end; it != end; ++it) {
      kill(*it, SIGKILL);
    }
  }

  std::unique_ptr<Client> openPdf(const std::string& path) {
    auto helper = Client::start(preview::HelperKind::Pdf, path);
    helper->keepChanges();
    helper->request({.op = op::Info}, [](const preview::HelperReply& reply) { expect(reply.ok(), "the PDF does not open"); });
    helper->drain();
    return helper;
  }

  std::vector<viewer::Mark> marks(Client& helper, std::uint32_t page) {
    std::vector<viewer::Mark> out;
    helper.request({.op = op::Marks, .a = page}, [&](const preview::HelperReply& reply) {
      if (reply.data) {
        out = viewer::readMarks(reply.data->bytes(), reply.msg.b);
      }
    });
    helper.drain();
    return out;
  }

  std::uint32_t pages(Client& helper) {
    std::uint32_t count = 0;
    helper.request({.op = op::Info}, [&](const preview::HelperReply& reply) { count = reply.msg.b; });
    helper.drain();
    return count;
  }

  preview::HelperMsg change(Client& helper, const preview::HelperMsg& msg, const std::vector<std::uint8_t>& body = {}) {
    preview::HelperMsg got;
    const auto answered = [&](const preview::HelperReply& reply) { got = reply.msg; };
    if (body.empty()) {
      helper.request(msg, answered);
    } else {
      const int fd = viewer::annot::sealedMemfd(body);
      helper.request(msg, fd, answered);
      close(fd);
    }
    helper.drain();
    return got;
  }

  std::uint32_t highlight(Client& helper, float y, std::uint32_t rgb) {
    const auto got = change(helper, {.op = op::AnnotAdd, .a = 0, .b = preview::kAnnotHighlight, .c = rgb}, viewer::annot::wordsBody({{40, y, 120, y + 12}}));
    expect(got.op == op::EditReply, "a mark is not taken");
    return got.b;
  }

  // As the next Viewer reads them from the disk.
  std::vector<Client::Sent> throughDisk(const fs::path& folder, int document, const std::vector<Client::Sent>& changes) {
    std::binary_semaphore done{0};
    std::function<void()> answer;
    andromeda::setFileWriteDonePoster([&](std::function<void()> run) {
      answer = std::move(run);
      done.release();
    });
    viewer::UnsavedChanges({folder}).keep({.path = "a.pdf", .savedDepth = 0, .file = std::nullopt}, document, changes, true);
    std::vector<Client::Sent> out;
    viewer::UnsavedChanges next({folder});
    next.find([&](std::unique_ptr<viewer::UnsavedChanges::Found> found) {
      if (found) {
        out = std::move(found->changes);
      }
    });
    done.acquire();
    answer();
    andromeda::setFileWriteDonePoster({});
    return out;
  }

  bool same(const std::vector<viewer::Mark>& a, const std::vector<viewer::Mark>& b) {
    return std::ranges::equal(a, b, [](const viewer::Mark& x, const viewer::Mark& y) { return x.id == y.id && x.kind == y.kind && x.rgb == y.rgb; });
  }
} // namespace

int main() {
  const fs::path dir = fs::temp_directory_path() / ("changes-again-" + std::to_string(getpid()));
  fs::create_directories(dir);
  const fs::path path = dir / "a.pdf";
  writePdf(path, "The trail leaves the road.");

  const auto file = viewer::OpenedFile::open(path);
  expect(file && file->same(), "a file that was opened is another one");
  expect(viewer::OpenedFile::open(dir) == nullptr && viewer::OpenedFile::open(dir / "none") == nullptr, "a folder is opened");
  auto helper = openPdf(file->path());

  // Marks, one taken back, one with another colour, the pages the other way round and one of them twice.
  const std::uint32_t yellow = highlight(*helper, 50, 0xffd400);
  highlight(*helper, 90, 0x8fe388);
  expect(change(*helper, {.op = op::Undo}).op == op::EditReply, "undo");
  expect(change(*helper, {.op = op::AnnotColor, .b = yellow, .c = 0xffa3cf}).op == op::EditReply, "a colour");
  std::vector<std::uint8_t> order(12);
  const std::uint32_t places[] = {1, 0, 1};
  std::memcpy(order.data(), places, sizeof(places));
  expect(change(*helper, {.op = op::PagesArrange}, order).op == op::EditReply, "an order of pages");
  const std::uint32_t late = highlight(*helper, 130, 0x8ecbff);
  const auto depth = change(*helper, {.op = op::AnnotAdd, .a = 1, .b = preview::kAnnotNote, .c = 0xffd400}, viewer::annot::noteBody({20, 200}, "Amay", "Ask")).c;
  expect(change(*helper, {.op = 0xffff}).op == op::Error && change(*helper, {.op = op::AnnotRemove, .b = 999999}).op == op::Error, "a wrong change is taken");
  const auto first = marks(*helper, 0);
  const auto second = marks(*helper, 1);
  expect(first.size() == 1 && first[0].id == late && second.size() == 2 && pages(*helper) == 3, "the document is another one before the loss");

  // Another file takes the name, and the helper goes with one change on its way.
  std::optional<preview::HelperMsg> during;
  helper->setLost([&](const preview::HelperMsg& msg) { during = msg; });
  writePdf(dir / "b.pdf", "Another text.");
  fs::rename(dir / "b.pdf", path);
  killHelpers();
  expect(change(*helper, {.op = op::AnnotRemove, .b = late}).op == 0 && !helper->alive(), "a helper that was killed answers");
  expect(during.has_value(), "nobody hears that the helper is gone");
  auto again = helper->takeChanges();
  expect(again.size() >= 7 && file->same(), "the changes are not kept");
  std::erase_if(again, [](const Client::Sent& sent) { return sent.msg.op == op::AnnotRemove; }); // to look at the rest

  for (int round = 0; round < 2; ++round) {
    if (round == 1) {
      again = throughDisk(dir / "kept", file->fd(), again);
    }
    helper = openPdf(file->path());
    std::uint32_t now = 0;
    for (const Client::Sent& sent : again) {
      helper->request(sent, [&](const preview::HelperReply& reply) {
        expect(reply.msg.op == op::EditReply, "a change is refused the second time");
        now = reply.msg.c;
      });
      helper->drain();
    }
    expect(now == depth && pages(*helper) == 3, "the history or the pages are not as they were");
    expect(same(marks(*helper, 0), first) && same(marks(*helper, 1), second), "the marks are not as they were");
    expect(change(*helper, {.op = op::Undo}).op == op::EditReply && marks(*helper, 1).size() == 1, "undo goes on after it");
    // The helper after this one gets the undo as well.
    const auto kept = helper->takeChanges();
    expect(kept.size() == again.size() + 1 && kept.back().msg.op == op::Undo, "the next helper would not get everything");
    killHelpers();
  }

  // The pages of another document, which is gone by then.
  helper = openPdf(file->path());
  {
    const auto other = viewer::OpenedFile::open(path);
    helper->request({.op = op::PagesIn, .a = 2}, other->fd(), [](const preview::HelperReply& reply) { expect(reply.msg.op == op::EditReply, "pages of another file"); });
    helper->drain();
  }
  fs::remove(path);
  again = throughDisk(dir / "pages", file->fd(), helper->takeChanges());
  helper = openPdf(file->path());
  expect(again.size() == 1, "the pages are not on the disk");
  for (const Client::Sent& sent : again) {
    helper->request(sent, [](const preview::HelperReply& reply) { expect(reply.msg.op == op::EditReply, "the pages are refused the second time"); });
    helper->drain();
  }
  expect(pages(*helper) == 4, "the pages of another document are not there again");

  // What ended two helpers is not asked again.
  helper = openPdf(file->path());
  helper->refuse({{op::Render, 1}});
  const auto draw = [&](std::uint32_t page) { return change(*helper, {.op = op::Render, .a = page, .b = 100, .c = 1000}).op; };
  expect(draw(1) == op::Error && draw(1 | 1U << preview::kTurnShift) == op::Error && draw(0) == op::Page, "the wrong page is refused");

  // Written into: its pages can be anything.
  std::ofstream(file->path(), std::ios::app) << "x";
  expect(!file->same(), "a file that was written into is the same");
  fs::remove_all(dir);
  if (g_failures == 0) {
    std::println("changes_again_test: all passed");
  }
  return g_failures == 0 ? 0 : 1;
}
