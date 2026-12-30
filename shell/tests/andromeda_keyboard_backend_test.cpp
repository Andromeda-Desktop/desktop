#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/andromeda/andromeda_keyboard_backend.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

using compositors::andromeda::AndromedaRuntime;

namespace {
  // A stand-in compositor socket: takes the shell's event-stream connection and writes event lines to it.
  class Server {
  public:
    Server() {
      char directory[] = "/tmp/andromeda-keyboard-test-XXXXXX";
      const auto* created = mkdtemp(directory);
      TEST_CHECK(created != nullptr);
      m_directory = created;
      m_path = m_directory + "/andromeda.sock";
      TEST_CHECK(setenv("ANDROMEDA_SOCKET", m_path.c_str(), 1) == 0);
      m_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
      TEST_CHECK(m_fd >= 0);
      sockaddr_un address{};
      address.sun_family = AF_UNIX;
      std::memcpy(address.sun_path, m_path.c_str(), m_path.size() + 1);
      TEST_CHECK(bind(m_fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0);
      TEST_CHECK(listen(m_fd, 4) == 0);
    }
    ~Server() {
      closeClient();
      close(m_fd);
      unlink(m_path.c_str());
      rmdir(m_directory.c_str());
    }
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    void accept() {
      pollfd ready{.fd = m_fd, .events = POLLIN, .revents = 0};
      TEST_CHECK(poll(&ready, 1, 3000) == 1);
      m_client = accept4(m_fd, nullptr, nullptr, SOCK_CLOEXEC);
      TEST_CHECK(m_client >= 0);
    }
    // The next request line the shell wrote.
    std::string request() {
      while (!m_input.contains('\n')) {
        pollfd ready{.fd = m_client, .events = POLLIN, .revents = 0};
        TEST_CHECK(poll(&ready, 1, 3000) == 1);
        char data[4096];
        const auto size = recv(m_client, data, sizeof(data), 0);
        TEST_CHECK(size > 0);
        m_input.append(data, static_cast<std::size_t>(size));
      }
      const auto end = m_input.find('\n');
      std::string line = m_input.substr(0, end);
      m_input.erase(0, end + 1);
      return line;
    }
    void send(AndromedaRuntime& runtime, const nlohmann::json& line) {
      const std::string text = line.dump() + "\n";
      TEST_CHECK(::send(m_client, text.data(), text.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(text.size()));
      runtime.dispatchPoll(POLLIN);
    }
    // Takes one request on a connection of its own and answers it.
    std::string answer(const nlohmann::json& line) const {
      pollfd ready{.fd = m_fd, .events = POLLIN, .revents = 0};
      TEST_CHECK(poll(&ready, 1, 3000) == 1);
      const int client = accept4(m_fd, nullptr, nullptr, SOCK_CLOEXEC);
      TEST_CHECK(client >= 0);
      std::string request;
      while (!request.contains('\n')) {
        char data[1024];
        const auto size = recv(client, data, sizeof(data), 0);
        TEST_CHECK(size > 0);
        request.append(data, static_cast<std::size_t>(size));
      }
      const std::string text = line.dump() + "\n";
      TEST_CHECK(::send(client, text.data(), text.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(text.size()));
      close(client);
      return request;
    }
    void expectNoRequest() const {
      pollfd ready{.fd = m_fd, .events = POLLIN, .revents = 0};
      TEST_CHECK(poll(&ready, 1, 0) == 0);
    }
    void closeClient() {
      if (m_client >= 0) {
        close(m_client);
        m_client = -1;
      }
    }

  private:
    std::string m_directory;
    std::string m_path;
    std::string m_input;
    int m_fd = -1;
    int m_client = -1;
  };

  nlohmann::json state(int current) {
    return {{"names", nlohmann::json::array({"English", "Nepali"})}, {"current_index", current}};
  }

  nlohmann::json event(int current, bool complete = true) {
    auto data = state(current);
    if (complete) {
      data["available"] = true;
    }
    return {{"event", "keyboard_layout"}, {"data", data}};
  }

  auto query(Server& server, const AndromedaKeyboardBackend& backend, const nlohmann::json& answer) {
    std::string request;
    std::thread reply([&] { request = server.answer(answer); });
    const auto result = backend.layoutState();
    reply.join();
    TEST_CHECK(nlohmann::json::parse(request).at("cmd") == "keyboard-layouts");
    return result;
  }

  void checkIndex(const std::optional<KeyboardLayoutState>& result, int current) {
    TEST_CHECK(result.has_value() && result->currentIndex == current && result->names.size() == 2);
  }
} // namespace

TEST_MAIN(andromeda_keyboard_backend) {
  Server server;
  AndromedaRuntime runtime;
  AndromedaKeyboardBackend backend(runtime);
  int changes = 0;
  backend.setChangeCallback([&changes] { ++changes; });
  server.accept();
  const auto subscribe = nlohmann::json::parse(server.request());
  TEST_CHECK(subscribe.at("cmd") == "subscribe");
  TEST_CHECK(subscribe.at("events") == nlohmann::json::array({"keyboard_layout"}));

  // No initial snapshot yet, or a legacy compositor that cannot send absence: do not cache.
  checkIndex(query(server, backend, {{"ok", state(0)}}), 0);
  checkIndex(query(server, backend, {{"ok", state(1)}}), 1);
  server.send(runtime, event(0, false));
  checkIndex(query(server, backend, {{"ok", state(0)}}), 0);
  checkIndex(query(server, backend, {{"ok", state(1)}}), 1);

  // A complete producer invalidates on each event; a queued older event never overrides the fresh reply.
  server.send(runtime, event(0));
  checkIndex(query(server, backend, {{"ok", state(1)}}), 1);
  for (int i = 0; i < 100; ++i) {
    checkIndex(backend.layoutState(), 1);
    TEST_CHECK(backend.currentLayoutName() == "Nepali");
  }
  server.expectNoRequest();

  // A local action invalidates immediately even before its event is delivered.
  std::string actionRequest;
  std::thread action([&] { actionRequest = server.answer({{"ok", nullptr}}); });
  TEST_CHECK(backend.cycleLayout());
  action.join();
  TEST_CHECK(nlohmann::json::parse(actionRequest).at("arg") == "keyboard-layout-next");
  checkIndex(query(server, backend, {{"ok", state(0)}}), 0);
  checkIndex(backend.layoutState(), 0);
  server.expectNoRequest();
  server.send(runtime, event(1));
  checkIndex(query(server, backend, {{"ok", state(0)}}), 0);

  std::thread rejected([&] { actionRequest = server.answer({{"err", "not found"}}); });
  TEST_CHECK(!backend.setLayout("Missing"));
  rejected.join();
  TEST_CHECK(nlohmann::json::parse(actionRequest).at("arg") == "keyboard-layout-set:Missing");
  checkIndex(query(server, backend, {{"ok", state(0)}}), 0);

  // Last keyboard gone: the explicit no-keyboard reply is cached, an unrelated error is not.
  server.send(runtime, {{"event", "keyboard_layout"},
      {"data", {{"available", false}, {"names", nlohmann::json::array()}, {"current_index", -1}}}});
  TEST_CHECK(!query(server, backend, {{"err", "temporary error"}}));
  TEST_CHECK(!query(server, backend, {{"err", "no keyboard"}}));
  for (int i = 0; i < 100; ++i) {
    TEST_CHECK(!backend.layoutState() && !backend.currentLayoutName());
  }
  server.expectNoRequest();
  server.send(runtime, event(0));
  checkIndex(query(server, backend, {{"ok", state(1)}}), 1);
  checkIndex(backend.layoutState(), 1);

  // Malformed state/event cannot establish an authoritative cache.
  server.send(runtime, {{"event", "keyboard_layout"}, {"data", {{"available", true}}}});
  checkIndex(query(server, backend, {{"ok", state(0)}}), 0);
  checkIndex(query(server, backend, {{"ok", state(1)}}), 1);
  server.send(runtime, event(1));
  TEST_CHECK(!query(server, backend, {{"ok", {{"names", nlohmann::json::array()}, {"current_index", 0}}}}));
  checkIndex(query(server, backend, {{"ok", state(1)}}), 1);

  // Disconnect invalidates even a previously authoritative answer, and a new stream may be legacy.
  server.closeClient();
  runtime.dispatchPoll(POLLHUP);
  checkIndex(query(server, backend, {{"ok", state(0)}}), 0);
  checkIndex(query(server, backend, {{"ok", state(1)}}), 1);
  runtime.cleanup();
  runtime.dispatchPoll(0);
  server.accept();
  TEST_CHECK(nlohmann::json::parse(server.request()).at("events") == nlohmann::json::array({"keyboard_layout"}));
  checkIndex(query(server, backend, {{"ok", state(0)}}), 0);
  server.send(runtime, event(0));
  checkIndex(query(server, backend, {{"ok", state(0)}}), 0);
  checkIndex(backend.layoutState(), 0);
  server.expectNoRequest();

  TEST_CHECK(changes == 8);
  backend.setChangeCallback({});
  return 0;
}
