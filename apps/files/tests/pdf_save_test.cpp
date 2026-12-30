#include "pdf_save.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
  void expect(bool ok, std::string_view what) {
    if (!ok) {
      std::cerr << "pdf_save_test: " << what << '\n';
      std::exit(1);
    }
  }

  void put(const fs::path& path, std::string_view bytes) {
    std::ofstream out(path, std::ios::binary);
    out << bytes;
    out.close();
    expect(out.good(), "write fixture");
  }

  std::string contents(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }

  bool noTemp(const fs::path& dir) {
    for (const auto& entry : fs::directory_iterator(dir)) {
      if (entry.path().filename().string().starts_with(".andromeda-pdf-"))
        return false;
    }
    return true;
  }
} // namespace

TEST_MAIN(pdf_save) {
  char directory[] = "/tmp/andromeda-pdf-test-XXXXXX";
  expect(::mkdtemp(directory) != nullptr, "create scratch directory");
  const fs::path base = directory;
  const fs::path dest = base / "report.pdf";
  const fs::path sibling = base / "report.pdf.part";
  const fs::path input = base / "source.pdf";
  const std::string document = "%PDF-1.4\n" + std::string(70000, 'x') + "\n%%EOF\n";
  put(input, document);
  put(sibling, "unrelated sibling");
  const int fd = ::open(input.c_str(), O_RDONLY | O_CLOEXEC);
  expect(fd >= 0 && ::lseek(fd, 12, SEEK_SET) == 12, "valid source descriptor with nonzero offset");

  using enum pdfSave::Result;
  const auto absent = pdfSave::inspectTarget(dest);
  expect(absent && !absent->replace, "snapshot confirms create-only");
  {
    pdfSave::CommitGate gate;
    expect(pdfSave::write(fd, *absent, gate) == Saved, "write exact PDF bytes to new target");
    expect(contents(dest) == document && contents(sibling) == "unrelated sibling", "bytes and unrelated .part preserved");
    expect(::lseek(fd, 0, SEEK_CUR) == 12, "source offset unchanged");
  }
  {
    pdfSave::CommitGate gate;
    expect(pdfSave::write(fd, *absent, gate) == Changed, "new file appeared since create-only selection");
    expect(contents(dest) == document && noTemp(base), "no-clobber leaves no intermediate file");
  }
  const auto approved = pdfSave::inspectTarget(dest);
  expect(approved && approved->replace.has_value(), "capture specific existing destination");
  put(dest, "other content changed in place");
  {
    pdfSave::CommitGate gate;
    expect(pdfSave::write(fd, *approved, gate) == Changed, "refuse edited file");
    expect(contents(dest) == "other content changed in place", "keep edit");
  }
  const auto refreshed = pdfSave::inspectTarget(dest);
  expect(refreshed && refreshed != approved, "new approval captures latest content");
  {
    pdfSave::CommitGate gate;
    expect(pdfSave::write(fd, *refreshed, gate) == Changed, "Print never replaces even an exact occupied target");
    expect(contents(dest) == "other content changed in place", "existing bytes preserved");
  }
  const auto copyTarget = pdfSave::inspectTarget(base / "report (2).pdf");
  expect(copyTarget && !copyTarget->replace, "copy target selected under a different name");
  {
    pdfSave::CommitGate gate;
    expect(pdfSave::write(fd, *copyTarget, gate) == Saved, "save under explicitly chosen copy name");
    expect(contents(copyTarget->path) == document && contents(dest) == "other content changed in place" &&
               contents(sibling) == "unrelated sibling", "copy, original and sibling are independent");
  }
  const auto old = pdfSave::inspectTarget(dest);
  expect(old.has_value(), "capture replacement target");
  fs::rename(dest, base / "saved-original.pdf");
  put(dest, "a different file");
  {
    pdfSave::CommitGate gate;
    expect(pdfSave::write(fd, *old, gate) == Changed, "do not replace a different object at the same path");
    expect(contents(dest) == "a different file", "new object preserved");
  }
  const auto different = base / "other";
  fs::create_directory(different);
  const auto differentTarget = different / "report.pdf";
  put(differentTarget, "same basename elsewhere");
  expect(pdfSave::inspectTarget(differentTarget) != old, "approval is not a basename");
  const auto oldDirectory = pdfSave::inspectTarget(differentTarget);
  expect(oldDirectory.has_value(), "capture exact directory");
  fs::rename(different, base / "old-other");
  fs::create_directory(different);
  put(differentTarget, "new directory with same spelling");
  {
    pdfSave::CommitGate gate;
    expect(pdfSave::write(fd, *oldDirectory, gate) == Changed, "replaced parent directory must be chosen again");
    expect(contents(differentTarget) == "new directory with same spelling", "replacement directory preserved");
  }
  fs::create_symlink(input, base / "linked.pdf");
  expect(!pdfSave::inspectTarget(base / "linked.pdf"), "symlink is not a writable regular-file selection");
  const auto cancelled = pdfSave::inspectTarget(base / "cancelled.pdf");
  expect(cancelled.has_value(), "valid destination for cancellation");
  {
    pdfSave::CommitGate gate;
    expect(gate.cancel(), "caller Close wins while PDF is still staging");
    expect(pdfSave::write(fd, *cancelled, gate) == Cancelled && !fs::exists(cancelled->path),
           "caller Close during staging prevents publication");
  }
  {
    pdfSave::CommitGate gate;
    expect(gate.beginCommit() && !gate.cancel(), "caller Close cannot reverse publication already admitted");
  }
  // Exercise real cross-thread arbitration: whichever side wins, the other cannot reverse the decision.
  for (int iter = 0; iter < 48; ++iter) {
    pdfSave::CommitGate gate;
    std::jthread cancel([&] { gate.cancel(); });
    const bool committing = gate.beginCommit();
    cancel.join();
    expect(committing != gate.cancelled() && !gate.beginCommit(), "commit and Close are mutually exclusive");
  }
  expect(noTemp(base) && noTemp(different), "private staging removed");
  (void)::close(fd);
  fs::remove_all(base);
  std::cout << "pdf_save_test: ok\n";
  return 0;
}
