#include "platform/document_open.h"

#include <cstdio>

int main() {
  DocumentOpen documents;
  const std::vector<std::string> paths{"/Users/a/one #1.mp4", "/Users/a/संगीत + 100%?.mp3", "/Users/a/one #1.mp4"};
  if (documents.submit(paths)) {
    return 1;
  }

  std::vector<std::vector<std::string>> calls;
  documents.setHandler([&](std::vector<std::string> uris) { calls.push_back(std::move(uris)); });
  if (documents.submit({}) || documents.submit({paths.front(), ""}) || documents.submit({"https://example.org/a"})
      || documents.submit({"relative.mp4"}) || documents.submit({std::string("/a\0b", 4)}) || !calls.empty()) {
    std::fputs("invalid selection opened documents\n", stderr);
    return 1;
  }
  if (!documents.submit(paths) || calls.size() != 1 || calls.front().size() != paths.size()) {
    std::fputs("one selection must reach the app in one request\n", stderr);
    return 1;
  }
  for (std::size_t i = 0; i < paths.size(); ++i) {
    if (uri::pathFromFileUri(calls.front()[i]) != paths[i]) {
      std::fputs("document order or path changed\n", stderr);
      return 1;
    }
  }
  if (!documents.submit({paths[1]}) || calls.size() != 2 || calls.back().size() != 1
      || uri::pathFromFileUri(calls.back().front()) != paths[1]) {
    return 1;
  }
  documents.setHandler({});
  return documents.submit(paths) || calls.size() != 2 ? 1 : 0;
}
