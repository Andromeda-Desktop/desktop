// The files of a kind from a file index played by this test: pages, word of changes, an index that goes away.
#include "core/timer_manager.h"
#include "protocols/ipc_channel.h"
#include "system/index_files.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <poll.h>
#include <print>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "index_files_test: {}", what);
      ++g_failures;
    }
  }

  // One client at a time; it is served from the loop below, so there is no thread.
  class Index {
  public:
    explicit Index(const std::string& path) : m_listen(ipc::listenUnix(path, SOCK_STREAM | SOCK_NONBLOCK, 4, 0, ipc::Stale::Replace)) {}
    void serve() {
      if (ipc::Fd one{accept4(m_listen.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC)}) {
        m_client = std::move(one);
        m_lines = ipc::LineReader(4096);
      }
      if (m_client && m_lines.readFrom(m_client.get()) != 0) {
        while (auto line = m_lines.nextLine()) {
          asked.push_back(*line);
        }
      }
    }
    void say(const std::string& answer) { expect(send(m_client.get(), answer.data(), answer.size(), MSG_NOSIGNAL) > 0, "the client reads"); }
    void hangUp() { m_client = {}; }
    std::vector<std::string> asked;

  private:
    ipc::Fd m_listen;
    ipc::Fd m_client;
    ipc::LineReader m_lines{4096};
  };

  template <typename Done> bool run(IndexFiles& files, Index* index, Done done, std::chrono::milliseconds most = std::chrono::seconds(5)) {
    const auto until = std::chrono::steady_clock::now() + most;
    while (std::chrono::steady_clock::now() < until) {
      if (index != nullptr) {
        index->serve();
      }
      if (done()) {
        return true;
      }
      std::vector<pollfd> fds;
      const std::size_t at = files.addPollFds(fds);
      poll(fds.data(), fds.size(), 5);
      files.dispatch(fds, at);
      TimerManager::instance().tick();
    }
    return false;
  }
} // namespace

int main() {
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("index-files-" + std::to_string(getpid()));
  std::filesystem::create_directories(dir);
  setenv("XDG_RUNTIME_DIR", dir.c_str(), 1);

  std::vector<IndexFiles::Found> told;
  const auto keep = [&](IndexFiles::Found found) { told.push_back(std::move(found)); };
  {
    IndexFiles files("audio", keep);
    files.start();
    expect(told.size() == 1 && told.front().roots.empty(), "without an index there is word at once");
    expect(!run(files, nullptr, [&] { return told.size() > 1; }, std::chrono::milliseconds(50)), "and only once");
  }
  told.clear();
  Index index((dir / "andromeda-index.sock").string());
  IndexFiles files("video", keep);
  files.start();
  const auto asked = [&](const char* line) { return run(files, &index, [&] { return !index.asked.empty() && index.asked.back() == line; }); };
  expect(asked("every video 0"), "it asks for the first page");
  expect(!run(files, &index, [&] { return !told.empty(); }, std::chrono::milliseconds(50)), "an index that is being built says nothing");
  index.say("at 7\nroot /home/a\nroot /mnt/d\n/home/a/x y.mp4\t5\t10\tf\tn\nmore 41\n\n");
  expect(asked("every video 41") && told.empty(), "then for the next");
  index.say("at 8\n/mnt/d/é.mkv\t-6\t11\tf\tn\nbroken\n/no/size\t1\n\n");
  expect(asked("changes video 7"), "what changed between the pages is asked for with the first number");
  expect(told.size() == 1 && told[0].files.size() == 2 && told[0].roots.size() == 2 && told[0].files[0].path == "/home/a/x y.mp4"
             && told[0].files[1].mtimeNs == -6 && told[0].files[1].size == 11,
         "all pages are one answer");
  index.say("at 8\n\n");
  expect(asked("every video 0"), "word of a change asks again");
  index.say("at 8\nroot /home/a\nroot /mnt/d\n/home/a/x y.mp4\t5\t10\tf\tn\n/mnt/d/é.mkv\t-6\t11\tf\tn\n\n");
  expect(asked("changes video 8") && told.size() == 1, "the same files are no news");
  index.say("at 9\n\n");
  expect(asked("every video 0"), "again");
  index.say("at 9\nroot /home/a\n/home/a/x y.mp4\t6\t10\tf\tn\n\n");
  expect(run(files, &index, [&] { return told.size() == 2; }) && told[1].files.size() == 1, "a drive that is gone, a file that changed");
  expect(asked("changes video 9"), "and it waits again");
  index.asked.clear();
  index.hangUp();
  expect(run(files, &index, [&] { return !index.asked.empty(); }, std::chrono::seconds(8)) && index.asked.back() == "every video 0" && told.size() == 2,
         "an index that starts again is asked again, the files stand meanwhile");
  std::filesystem::remove_all(dir);
  return g_failures == 0 ? 0 : 1;
}
