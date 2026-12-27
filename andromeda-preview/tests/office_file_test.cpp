#include "../src/office_file.h"

#include <cstdio>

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
  return failures;
}
