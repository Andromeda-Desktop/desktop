// The Files provider against a stand-in index daemon: the row found by its text asks for the line that matched, one
// line at a time, on a connection of its own.
#include "i18n/i18n_service.h"
#include "launcher/files_provider.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <map>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
  // Serves on the test's own thread, between the provider's polls.
  class Daemon {
  public:
    explicit Daemon(const fs::path& path) : m_listen(socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)) {
      sockaddr_un addr{};
      addr.sun_family = AF_UNIX;
      std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
      TEST_CHECK(bind(m_listen, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0 && listen(m_listen, 4) == 0);
    }
    ~Daemon() {
      drop();
      close(m_listen);
    }
    void drop() {
      for (const auto& [fd, in] : m_clients) {
        close(fd);
      }
      m_clients.clear();
    }
    void serve() {
      for (int fd = accept(m_listen, nullptr, nullptr); fd >= 0; fd = accept(m_listen, nullptr, nullptr)) {
        m_clients[fd];
      }
      for (auto& [fd, in] : m_clients) {
        char buffer[4096];
        const ssize_t got = recv(fd, buffer, sizeof(buffer), MSG_DONTWAIT);
        in.append(buffer, got > 0 ? static_cast<std::size_t>(got) : 0);
        for (std::size_t end = in.find('\n'); end != std::string::npos; end = in.find('\n')) {
          const std::string line = in.substr(0, end);
          in.erase(0, end + 1);
          requests.push_back(line);
          std::string out = "\n";
          if (line.starts_with("query")) {
            out = "/d/notes.txt\t3\t9\tf\tc\n/d/budget.txt\t2\t9\tf\tn\n/d/plan.pdf\t1\t9\tf\tc\n\n";
          } else if (line.starts_with("passage")) {
            out = line.ends_with("/d/notes.txt") ? "the budget was late\n\n" : "\n";
          }
          TEST_CHECK(send(fd, out.data(), out.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(out.size()));
        }
      }
    }
    std::vector<std::string> requests;
    [[nodiscard]] std::size_t clients() const { return m_clients.size(); }

  private:
    int m_listen;
    std::map<int, std::string> m_clients;
  };
} // namespace

TEST_MAIN(files_provider) {
  i18n::Service::instance().init("en");
  const fs::path dir = fs::temp_directory_path() / std::format("files-provider-{}", getpid());
  fs::create_directories(dir);
  setenv("XDG_RUNTIME_DIR", dir.c_str(), 1);
  Daemon daemon(dir / "andromeda-index.sock");
  FilesProvider files(nullptr, nullptr, [](auto done) { done({}); });
  int changes = 0;
  files.setResultsChangedCallback([&] { ++changes; });

  const auto turn = [&] {
    std::vector<pollfd> fds{{.fd = -1, .events = 0, .revents = 0}}; // another source's
    files.addPollFds(fds);
    daemon.serve();
    poll(fds.data(), fds.size(), 5);
    files.dispatch(fds, 1);
    TimerManager::instance().tick();
  };
  const auto until = [&](const auto& done) {
    for (int i = 0; i < 400 && !done(); ++i) {
      turn();
    }
    TEST_CHECK(done());
  };

  // The first letters get the daemon ready, once and without a sign of it; the query behind them gets its own answer.
  (void)files.query("");
  (void)files.query("~/b");
  TEST_CHECK(daemon.requests.empty() && daemon.clients() == 0);
  for (const char* text : {"b", "bu"}) {
    TEST_CHECK(files.query(text).empty() && !files.isLoading() && files.answeredQuery() == text);
  }
  const int typed = changes;
  (void)files.query("budget");
  until([&] { return files.answeredQuery() == "budget"; });
  TEST_CHECK(changes == typed + 1 && files.query("budget").size() == 4);
  TEST_CHECK((daemon.requests == std::vector<std::string>{"load", "query 8 budget"}));
  files.reset();
  (void)files.query("b"); // still ready from the query
  for (int i = 0; i < 5; ++i) {
    turn();
  }
  TEST_CHECK(daemon.requests.size() == 2);
  daemon.requests.clear();

  (void)files.query("budget");
  until([&] { return files.answeredQuery() == "budget"; });
  const auto rows = files.query("budget");
  TEST_CHECK(rows.size() == 4); // with "Show all files"
  TEST_CHECK(daemon.requests.size() == 1); // nothing is read before a row is selected

  // Found by its name: no line. Found by its text: the line comes later and says so.
  TEST_CHECK(files.previewText(rows[1]).empty() && files.previewText(rows[3]).empty());
  const int before = changes;
  TEST_CHECK(files.previewText(rows[0]).empty());
  TEST_CHECK(files.previewText(rows[0]).empty()); // asks once
  // Moving on before the answer: the next one waits its turn.
  TEST_CHECK(files.previewText(rows[2]).empty());
  until([&] { return daemon.requests.size() == 3 && changes > before; });
  TEST_CHECK(daemon.requests[1] == "passage budget\t/d/notes.txt" && daemon.requests[2] == "passage budget\t/d/plan.pdf");
  TEST_CHECK(daemon.clients() == 2);
  TEST_CHECK(files.previewText(rows[0]) == "the budget was late");
  for (int i = 0; i < 5; ++i) {
    turn();
  }
  TEST_CHECK(files.previewText(rows[2]).empty()); // no such line, and it is not asked again
  TEST_CHECK(daemon.requests.size() == 3 && changes == before + 1);

  // The daemon goes away: the rows stay, and a new search connects again.
  daemon.drop();
  for (int i = 0; i < 5; ++i) {
    turn();
  }
  TEST_CHECK(files.query("budget").size() == 4);
  (void)files.query("budgets");
  until([&] { return files.answeredQuery() == "budgets" && !files.isLoading(); });
  TEST_CHECK(files.query("budgets").size() == 4);
  TEST_CHECK(files.previewText(rows[0]).empty());
  until([&] { return files.previewText(rows[0]) == "the budget was late"; });

  // Without a daemon the first letters change nothing.
  setenv("XDG_RUNTIME_DIR", (dir / "none").c_str(), 1);
  FilesProvider alone(nullptr, nullptr, [](auto done) { done({}); });
  int shown = 0;
  alone.setResultsChangedCallback([&] { ++shown; });
  TEST_CHECK(alone.query("b").empty() && !alone.isLoading() && alone.answeredQuery() == "b" && shown == 0);

  fs::remove_all(dir);
  return 0;
}
