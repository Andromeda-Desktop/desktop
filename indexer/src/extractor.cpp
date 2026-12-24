#include "extractor.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <charconv>
#include <filesystem>
#include <string_view>

namespace andromeda::index {

  namespace {
    constexpr int kExtractTimeoutMs = 30'000;
    // Digits of kMaxText and the newline, with room to spare.
    constexpr std::size_t kMaxHeader = 16;

    // The request word andromeda-index-extract reads before the path.
    std::string_view helperKindName(DocumentKind kind) {
      switch (kind) {
      case DocumentKind::Html:
        return "html";
      case DocumentKind::Pdf:
        return "pdf";
      case DocumentKind::Zip:
        return "zip";
      case DocumentKind::Photo:
        return "photo";
      case DocumentKind::Audio:
        return "audio";
      case DocumentKind::None:
      case DocumentKind::Text:
        break;
      }
      return {};
    }
  } // namespace

  Extractor::Extractor() {
    std::error_code ec;
    const auto helper = std::filesystem::read_symlink("/proc/self/exe", ec).parent_path() / "andromeda-index-extract";
    int toChild[2] = {-1, -1};
    int fromChild[2] = {-1, -1};
    if (ec || pipe2(toChild, O_CLOEXEC) != 0 || pipe2(fromChild, O_CLOEXEC) != 0) {
      return;
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, toChild[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, fromChild[1], STDOUT_FILENO);
    const std::string path = helper.string();
    char* argv[] = {const_cast<char*>(path.c_str()), nullptr};
    // The indexer ignores SIGPIPE; the extractor starts with the default.
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t pipeSignal;
    sigemptyset(&pipeSignal);
    sigaddset(&pipeSignal, SIGPIPE);
    posix_spawnattr_setsigdefault(&attr, &pipeSignal);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);
    const bool started = posix_spawn(&m_pid, path.c_str(), &actions, &attr, argv, environ) == 0;
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    close(toChild[0]);
    close(fromChild[1]);
    if (!started) {
      close(toChild[1]);
      close(fromChild[0]);
      m_pid = -1;
      return;
    }
    m_in = toChild[1];
    m_out = fromChild[0];
  }

  Extractor::~Extractor() {
    if (m_in >= 0) {
      close(m_in);
    }
    if (m_out >= 0) {
      close(m_out);
    }
    if (m_pid > 0) {
      kill(m_pid, SIGKILL);
      waitpid(m_pid, nullptr, 0);
    }
  }

  std::optional<std::optional<std::string>> Extractor::extract(DocumentKind kind, const std::string& path) {
    const std::string line = std::string(helperKindName(kind)) + ' ' + path + '\n';
    if (write(m_in, line.data(), line.size()) != static_cast<ssize_t>(line.size())) {
      return std::nullopt;
    }
    std::string header;
    while (!header.ends_with('\n')) {
      char c = 0;
      if (header.size() > kMaxHeader || !readExact(&c, 1)) {
        return std::nullopt;
      }
      header += c;
    }
    if (header == "-\n") {
      return std::optional<std::string>();
    }
    std::size_t size = 0;
    const auto [end, error] = std::from_chars(header.data(), header.data() + header.size() - 1, size);
    if (error != std::errc() || end != header.data() + header.size() - 1 || size > kMaxText) {
      return std::nullopt;
    }
    std::string text(size, '\0');
    if (!readExact(text.data(), text.size())) {
      return std::nullopt;
    }
    return std::optional(std::move(text));
  }

  bool Extractor::readExact(char* data, std::size_t size) {
    while (size > 0) {
      pollfd p{.fd = m_out, .events = POLLIN, .revents = 0};
      if (poll(&p, 1, kExtractTimeoutMs) <= 0) {
        return false;
      }
      const ssize_t n = read(m_out, data, size);
      if (n <= 0) {
        return false;
      }
      data += n;
      size -= static_cast<std::size_t>(n);
    }
    return true;
  }

} // namespace andromeda::index
