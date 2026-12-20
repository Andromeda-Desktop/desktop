#include "platform/document_open.h"

#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace {
  void check(bool ok, const char* message) {
    if (!ok) {
      std::fprintf(stderr, "document_open: %s\n", message);
      std::exit(1);
    }
  }

  using Files = std::vector<std::string>;
  const Files paths{"/Users/a/one #1.mp4", "/Users/a/संगीत + 100%?.mp3", "/Users/a/one #1.mp4"};

  void selections() {
    DocumentOpen documents;
    std::vector<Files> calls;
    std::vector<bool> replies;
    const auto reply = [&](bool ok) { replies.push_back(ok); };
    documents.submit(paths, reply);
    check(replies == std::vector<bool>{false}, "non-participating app accepted files");
    replies.clear();
    documents.setHandler([&](const Files& uris) {
      calls.push_back(uris);
      return true;
    });
    documents.submit({}, reply);
    documents.submit({paths.front(), ""}, reply);
    documents.submit({"ftp://example.org/a"}, reply);
    documents.submit({"https://"}, reply);
    documents.submit({"http://example.org/a b"}, reply);
    documents.submit({"relative.mp4"}, reply);
    documents.submit({std::string("/a\0b", 4)}, reply);
    documents.submit({std::string("http://example.org/a\0b", 22)}, reply);
    documents.submit({paths.front(), "javascript:alert(1)"}, reply);
    check(calls.empty() && replies == std::vector<bool>(9, false), "invalid selection was not rejected as a batch");
    replies.clear();
    documents.submit(paths, reply);
    check(calls.empty() && replies.empty(), "cold launch answered before the window was ready");
    documents.started();
    check(replies == std::vector<bool>{true} && calls.size() == 1 && calls.front().size() == paths.size(),
          "one selection did not reach the app in one request");
    for (std::size_t i = 0; i < paths.size(); ++i) {
      check(uri::pathFromFileUri(calls.front()[i]) == paths[i], "document order or path changed");
    }
    documents.submit(paths, reply);
    documents.submit(paths, reply);
    check(calls.size() == 3 && replies == std::vector<bool>(3, true), "repeated Finder opens were collapsed");
  }

  void webUrls() {
    DocumentOpen documents;
    std::vector<Files> calls;
    std::vector<bool> replies;
    documents.setHandler([&](const Files& items) {
      calls.push_back(items);
      return true;
    });
    documents.started();
    const Files mixed{"http://127.0.0.1:9/token/clip.mp4", paths.front(), "https://example.org/a.mov?x=1"};
    documents.submit(mixed, [&](bool ok) { replies.push_back(ok); });
    check(replies == std::vector<bool>{true} && calls.size() == 1, "a web URL was not delivered");
    check(calls.front().size() == 3 && calls.front()[0] == mixed[0] && calls.front()[2] == mixed[2],
          "a web URL was changed on the way");
    check(uri::pathFromFileUri(calls.front()[1]) == paths.front(), "a path beside web URLs was not a file URI");
  }

  void launchArgument() {
    const Files single{uri::fileUri(paths.front())};
    const Files playlist{uri::fileUri(paths[1]), single.front(), single.front()};
    for (const auto source : {DocumentOpen::Source::External, DocumentOpen::Source::LaunchArgument}) {
      for (const auto& selection : {single, playlist}) {
        DocumentOpen documents;
        std::vector<Files> calls;
        std::vector<bool> replies;
        documents.setHandler([&](const Files& selected) {
          calls.push_back(selected);
          return true;
        });
        documents.submit({paths.front()}, [&](bool ok) { replies.push_back(ok); }, source);
        check(!documents.bindLaunchSelection(selection, std::nullopt)
              && !documents.bindLaunchSelection(selection, selection.size())
              && !documents.bindLaunchSelection(playlist, 0), "unrelated CLI input was dropped");
        if (!documents.bindLaunchSelection(selection, selection.size() == 1 ? 0 : 1)) {
          calls.push_back(selection);
        }
        documents.started();
        auto expected = std::vector<Files>{selection};
        if (source == DocumentOpen::Source::External) {
          expected.push_back(single);
        }
        check(calls == expected && replies == std::vector<bool>{true}, "argv playlist replaced or Finder open lost");
        check(!documents.bindLaunchSelection(single, 0), "argv suppression outlived startup");
      }
    }
  }

  void overlappingOpen() {
    DocumentOpen documents;
    std::string order;
    documents.setHandler([&](const Files& files) {
      order += "open ";
      return files.front() == uri::fileUri(paths.front());
    });
    documents.submit(paths, [&](bool ok) { order += ok ? "accepted " : "bad "; });
    documents.submit({paths[1]}, [&](bool ok) { order += ok ? "bad " : "busy "; });
    check(order == "busy ", "a second open was deferred or answered for the first request");
    documents.started();
    documents.submit(paths, [&](bool ok) { order += ok ? "again " : "bad "; });
    check(order == "busy open accepted open again ", "open was lost after the cold request completed");
  }

  void failedStartup() {
    DocumentOpen documents;
    int calls = 0;
    std::vector<bool> replies;
    const auto reply = [&](bool ok) { replies.push_back(ok); };
    documents.setHandler([&](const Files&) { ++calls; return true; });
    documents.submit(paths, reply);
    documents.submit(paths, reply);
    documents.stop();
    documents.stop();
    documents.started();
    documents.submit(paths, reply);
    check(calls == 0 && replies == std::vector<bool>(3, false), "failed startup lost a reply or accepted a late open");
  }

  void rejectedOpen() {
    DocumentOpen documents;
    std::vector<bool> replies;
    documents.setHandler([&](const Files&) {
      if (replies.size() == 1) {
        throw std::runtime_error("window setup failed");
      }
      return replies.size() == 2;
    });
    documents.started();
    for (int i = 0; i < 3; ++i) {
      documents.submit(paths, [&](bool ok) { replies.push_back(ok); });
    }
    check(replies == std::vector<bool>{false, false, true}, "app failure was acknowledged or broke later opens");
  }

  void reentrantQuit() {
    DocumentOpen documents;
    std::string order;
    documents.setHandler([&](const Files&) {
      order += "open ";
      documents.submit(paths, [&](bool ok) { order += ok ? "bad " : "nested "; });
      documents.stop();
      check(order == "second open nested first late ", "logout deferred replies past teardown");
      return true;
    });
    documents.submit(paths, [&](bool ok) {
      order += ok ? "bad " : "first ";
      documents.submit(paths, [&](bool accepted) { order += accepted ? "bad " : "late "; });
    });
    documents.submit(paths, [&](bool ok) { order += ok ? "bad " : "second "; });
    documents.started();
    check(order == "second open nested first late ", "reentrant quit dispatched a document or reordered replies");
  }
} // namespace

int main() {
  selections();
  webUrls();
  launchArgument();
  overlappingOpen();
  failedStartup();
  rejectedOpen();
  reentrantQuit();
}
