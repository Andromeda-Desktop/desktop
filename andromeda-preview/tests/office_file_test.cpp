#include "../src/office_file.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>

// A file's name may hold anything: it must reach LibreOffice as a name, never as more of the call.
int main() {
  int failures = 0;
  const auto expect = [&](const char* name, const char* want) {
    const std::string got = preview::officeMacroUrl(name, "/c/made.pdf");
    if (got != std::string("macro:///Standard.Module1.Make(\"file://") + want + "\",\"file:///c/made.pdf\")") {
      std::fprintf(stderr, "FAIL %s: %s\n", name, got.c_str());
      ++failures;
    }
  };
  expect("/a/Report.docx", "/a/Report.docx");
  expect("/a/My report.docx", "/a/My%2520report.docx");
  expect("/a/x\",\"file:///home/b.pdf\").docx", "/a/x%2522,%2522file:///home/b.pdf%2522).docx");
  expect("/a/100%22.docx", "/a/100%252522.docx");

  // LibreOffice runs with no network and only the document, its profile and the work folder; nothing else of the user's.
  const auto args = preview::officeSandbox("/usr/bin/true", "/home/a/Letter.docx", "/c/profile", "/c/work");
  const auto has = [&](std::initializer_list<const char*> wanted) {
    return std::ranges::search(args, wanted, [](const std::string& a, const char* b) { return a == b; }).begin() != args.end();
  };
  const auto writable = std::ranges::count(args, "--bind");
  if (args.front() != "bwrap" || !has({"--unshare-all"}) || !has({"--ro-bind", "/home/a/Letter.docx", "/home/a/Letter.docx"})
      || !has({"--bind", "/c/profile", "/c/profile"}) || !has({"--bind", "/c/work", "/c/work"}) || writable != 2
      || std::ranges::contains(args, "/") || std::ranges::contains(args, "/home/a")) {
    std::fprintf(stderr, "FAIL: LibreOffice is not in its sandbox\n");
    ++failures;
  }
  // One the user unpacked is seen from inside, by its own folder alone.
  char here[] = "/tmp/office-file-test-XXXXXX";
  if (::mkdtemp(here) != nullptr) {
    const std::filesystem::path office = std::filesystem::path(here) / "libreoffice";
    std::filesystem::create_directories(office / "program");
    std::ofstream(office / "program" / "soffice") << "x";
    const auto own = preview::officeSandbox((office / "program" / "soffice").string(), {}, "/c/profile", "/c/work");
    if (!std::ranges::contains(own, office.string()) || std::ranges::contains(own, std::string(here))) {
      std::fprintf(stderr, "FAIL: a LibreOffice of the user's own is not in its sandbox\n");
      ++failures;
    }
    std::filesystem::remove_all(here);
  }
  return failures;
}
