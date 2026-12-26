#include "save_file.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <print>
#include <string>

namespace fs = std::filesystem;

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "save_file_test: {}", what);
      ++g_failures;
    }
  }

  void write(const fs::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; }

  std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }

  std::size_t files(const fs::path& folder) {
    return static_cast<std::size_t>(std::distance(fs::directory_iterator(folder), fs::directory_iterator()));
  }
} // namespace

int main() {
  std::string name = (fs::temp_directory_path() / "viewer-save.XXXXXX").string();
  if (mkdtemp(name.data()) == nullptr) {
    return 1;
  }
  const fs::path folder = name;
  const fs::path target = folder / "Report.pdf";
  const fs::path part = folder / ".Report.pdf.part";

  write(target, "opened");
  const auto opened = viewer::FileId::read(target);
  expect(opened && !viewer::otherVersion(target, opened), "the file that was opened is not another version");

  write(part, "first save");
  const auto first = viewer::placeOver(part, target, opened);
  expect(first.ok() && first.path == target && read(target) == "first save", "a save replaces the version it knows");
  expect(first.file == viewer::FileId::read(target), "a save knows the version it wrote");

  write(part, "second save");
  const auto second = viewer::placeOver(part, target, first.file);
  expect(second.ok() && read(target) == "second save", "a second save follows the first");

  // Another program renames its own file over the document.
  write(folder / "sync", "from the other program");
  fs::rename(folder / "sync", target);
  write(part, "too late");
  const auto late = viewer::placeOver(part, target, second.file);
  expect(!late.ok() && late.other == viewer::FileId::read(target), "a replaced file is reported");
  expect(read(target) == "from the other program", "a replaced file is kept");
  expect(!fs::exists(part), "a refused save leaves no temporary file");

  // Another program writes into the same file.
  const auto before = viewer::FileId::read(target);
  write(target, "written in place, and longer than before");
  const auto after = viewer::FileId::read(target);
  expect(before && after && before->sameFile(*after) && viewer::otherVersion(target, before) == after,
         "a file written in place is another version");

  // Replace answers for the version the person was told about, not for a third one.
  write(part, "replacing");
  expect(!viewer::placeOver(part, target, before).ok(), "Replace does not take a version nobody was asked about");
  write(part, "replacing");
  expect(viewer::placeOver(part, target, after).ok() && read(target) == "replacing", "Replace takes the version it was given");

  write(part, "mine");
  const auto beside = viewer::placeBeside(part, target);
  expect(beside.path == folder / "Report (edited).pdf" && read(beside.path) == "mine", "a copy goes beside the file");
  expect(beside.file == viewer::FileId::read(beside.path), "a copy knows its version");
  expect(read(target) == "replacing", "a copy leaves the file as it is");
  write(part, "mine again");
  const auto next = viewer::placeBeside(part, target);
  expect(next.path == folder / "Report (edited 2).pdf" && read(beside.path) == "mine", "a copy never replaces another copy");

  fs::remove(target);
  expect(!viewer::otherVersion(target, after), "a file that is gone is not another version");
  write(part, "back");
  expect(viewer::placeOver(part, target, after).ok() && read(target) == "back", "a file that is gone is written again");

  expect(!viewer::placeBeside(part, target).ok() && !viewer::placeOver(part, target, viewer::FileId::read(target)).ok(),
         "nothing to place is a failure");
  expect(files(folder) == 3, "the three documents are all that is left");

  fs::remove_all(folder);
  return g_failures == 0 ? 0 : 1;
}
