#include "../src/helper_client.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unistd.h>

namespace {
  std::string writeTemp(const std::string& name, const std::string& body) {
    const std::string path = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") + "/" + name + "-"
        + std::to_string(getpid());
    std::ofstream(path) << body;
    return path;
  }
} // namespace

int main(int argc, char** argv) {
  using namespace preview;
  int failures = 0;
  if (argc == 2) {
    const auto open = [path = argv[1]](const std::string& password) {
      HelperMsg result{};
      if (auto helper = HelperClient::start(HelperKind::Pdf, path)) {
        const std::vector<std::uint8_t> bytes(password.begin(), password.end());
        helper->request({.op = op::Info}, bytes, [&](const HelperReply& reply) { result = reply.msg; });
        helper->drain();
      }
      return result;
    };
    for (const char* attempt : {"", "wrong"}) {
      const auto locked = open(attempt);
      if (locked.op != op::Error || locked.a != kPasswordRequired) {
        std::fprintf(stderr, "FAIL locked PDF: expected password challenge; op=%u, reason=%u, retry=%d\n", locked.op, locked.a, *attempt != 0);
        return 1;
      }
    }
    const auto unlocked = open("secret");
    if (unlocked.op != op::InfoReply || unlocked.b != 1 || !unlocked.c || !unlocked.d) {
      std::fprintf(stderr, "FAIL locked PDF: expected one readable page\n");
      return 1;
    }
    return 0;
  }

  const std::string textPath = writeTemp("preview-text", "line one\nline two\n");
  auto text = HelperClient::start(HelperKind::Text, textPath);
  std::string got;
  bool answered = false;
  if (text) {
    text->request({.op = op::Text}, [&](const HelperReply& reply) {
      answered = true;
      if (reply.msg.op == op::TextReply && reply.data) {
        got.assign(reinterpret_cast<const char*>(reply.data->bytes().data()), reply.msg.a);
      }
    });
    text->drain();
  }
  if (!answered || got != "line one\nline two\n") {
    std::fprintf(stderr, "FAIL text reply: answered=%d got='%s'\n", answered, got.c_str());
    ++failures;
  }

  // A rejected document has a typed error, distinct from a dead helper.
  const std::string pdfPath = writeTemp("preview-bad", "%PDF-1.7\nbroken");
  auto pdf = HelperClient::start(HelperKind::Pdf, pdfPath);
  bool failed = false;
  if (pdf) {
    pdf->request({.op = op::Info}, [&](const HelperReply& reply) {
      failed = reply.msg.op == op::Error && reply.msg.a != kPasswordRequired && !reply.payload.empty();
    });
    pdf->drain();
  }
  if (!failed) {
    std::fprintf(stderr, "FAIL broken pdf: failed=%d\n", failed);
    ++failures;
  }

  unlink(textPath.c_str());
  unlink(pdfPath.c_str());
  return failures == 0 ? 0 : 1;
}
