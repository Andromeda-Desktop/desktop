#include "compositors/andromeda/andromeda_event_handler.h"
#include "compositors/andromeda/andromeda_output_backend.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/andromeda/andromeda_workspace_backend.h"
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
      char directory[] = "/tmp/noctalia-slide-test-XXXXXX";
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

  nlohmann::json slide(const std::string& output, const std::string& phase, double progress) {
    return {{"event", "workspace_slide"},
            {"data",
             {{"output", output},
              {"phase", phase},
              {"from", output + ":1"},
              {"to", output + ":2"},
              {"progress", progress},
              {"time_ms", 1000.0}}}};
  }

  nlohmann::json outputs(const std::vector<std::string>& names) {
    nlohmann::json data = nlohmann::json::array();
    for (const auto& name : names) {
      data.push_back({{"name", name}, {"powered", true}});
    }
    return {{"event", "outputs"}, {"data", data}};
  }
  struct Counter final : compositors::andromeda::AndromedaEventHandler {
    explicit Counter(AndromedaRuntime& owner) : AndromedaEventHandler(owner, {"overview"}) {}
    void handleEvent(std::string_view event, const nlohmann::json& data) override {
      if (event == "overview") {
        seen.push_back(data.value("n", 0));
      }
    }
    std::vector<int> seen;
  };

  // Commands on the event stream: a reply is a line without `event`, and replies answer in the order asked.
  void checkStreamCommands(Server& server, AndromedaRuntime& runtime) {
    const Counter counter(runtime);
    std::vector<std::string> replies;
    const auto record = [&replies](const char* who) {
      return [&replies, who](const std::optional<nlohmann::json>& reply) {
        replies.push_back(std::string(who) + " " + (reply ? reply->dump() : "none"));
      };
    };
    const auto event = [](int n) { return nlohmann::json{{"event", "overview"}, {"data", {{"n", n}}}}; };

    // A reply between two events.
    TEST_CHECK(runtime.sendStreamCommand("outputs", record("a")));
    TEST_CHECK(nlohmann::json::parse(server.request()) == nlohmann::json({{"cmd", "outputs"}}));
    server.send(runtime, event(1));
    TEST_CHECK(replies.empty());
    server.send(runtime, {{"ok", 1}});
    server.send(runtime, event(2));
    TEST_CHECK(replies == std::vector<std::string>({R"(a {"ok":1})"}));
    TEST_CHECK(counter.seen == std::vector<int>({1, 2}));

    // Two commands waiting are answered oldest first, and an error reply answers one without ending the stream.
    replies.clear();
    TEST_CHECK(runtime.sendStreamCommand("outputs", record("b")));
    TEST_CHECK(runtime.sendStreamCommand("outputs", record("c")));
    server.request();
    server.request();
    server.send(runtime, {{"err", "no"}});
    server.send(runtime, {{"ok", 3}});
    TEST_CHECK(replies == std::vector<std::string>({R"(b {"err":"no"})", R"(c {"ok":3})"}));
    TEST_CHECK(runtime.pollFd() >= 0);

    // A stream that ends drops the waiting command and tells its caller, once.
    replies.clear();
    TEST_CHECK(runtime.sendStreamCommand("outputs", record("d")));
    server.closeClient();
    runtime.dispatchPoll(POLLIN | POLLHUP);
    TEST_CHECK(replies == std::vector<std::string>({"d none"}));
    TEST_CHECK(!runtime.sendStreamCommand("outputs", record("e")) && replies.size() == 1);
  }

  // The work areas asked for on a stream that ends are asked for again on the next one.
  void checkWorkAreaRetry(Server& server, AndromedaRuntime& runtime) {
    const auto reconnect = [&] {
      runtime.cleanup();
      server.closeClient();
      runtime.dispatchPoll(0);
      server.accept();
      server.request();
      server.request();
    };
    reconnect();
    AndromedaOutputBackend backend(runtime);
    int answered = 0;
    backend.requestOutputWorkAreas([&answered] { ++answered; });
    TEST_CHECK(nlohmann::json::parse(server.request()).value("cmd", "") == "outputs");
    reconnect();
    TEST_CHECK(answered == 0);
    server.send(runtime, outputs({"DP-1"}));
    TEST_CHECK(nlohmann::json::parse(server.request()).value("cmd", "") == "outputs");
    const nlohmann::json area = {
        {"name", "DP-1"},
        {"position", {{"x", 0}, {"y", 0}}},
        {"usable_area", {{"x", 0}, {"y", 40}, {"width", 1280}, {"height", 608}}},
    };
    server.send(runtime, {{"ok", nlohmann::json::array({area})}});
    TEST_CHECK(answered == 1);
    const std::unordered_map<std::string, OutputWorkArea> expected{{"DP-1", {0, 40, 1280, 608}}};
    TEST_CHECK(backend.outputWorkAreas() == expected);
  }

} // namespace

TEST_MAIN(andromeda_workspace_slide) {
  Server server;
  AndromedaRuntime runtime;
  AndromedaWorkspaceBackend backend(runtime);
  int changes = 0;
  backend.setSlideChangeCallback([&changes] { ++changes; });
  server.accept();

  // workspace_slide goes in a request of its own, so a compositor that does not know it rejects only that request.
  const auto events = nlohmann::json::parse(server.request());
  TEST_CHECK(events.value("cmd", "") == "subscribe");
  const auto named = [&events](const char* name) {
    return std::ranges::find(events.at("events"), nlohmann::json(name)) != events.at("events").end();
  };
  TEST_CHECK(!named("workspace_slide") && named("windows"));
  const auto slides = nlohmann::json::parse(server.request());
  TEST_CHECK(slides.at("events") == nlohmann::json::array({"workspace_slide"}));

  // The rejection keeps the stream: the other events still arrive.
  server.send(runtime, {{"err", "unknown subscription event: workspace_slide"}});
  TEST_CHECK(runtime.pollFd() >= 0);
  server.send(runtime, {{"event", "overview"}, {"data", {{"open", true}}}});
  TEST_CHECK(backend.hasOverviewState() && backend.isOverviewOpen());

  // Where a window can go: its own output first, positions and names as the compositor gave them.
  server.send(runtime, {{"event", "workspaces"}, {"data", nlohmann::json::array({
      {{"id", "DP-1:1"}, {"output", "DP-1"}, {"index", 1}, {"named", false}, {"name", "1"}, {"occupied", false}},
      {{"id", "HDMI-A-1:1"}, {"output", "HDMI-A-1"}, {"index", 1}, {"named", true}, {"name", "Mail"}, {"occupied", false}},
      {{"id", "HDMI-A-1:2"}, {"output", "HDMI-A-1"}, {"index", 2}, {"named", false}, {"name", "2"}, {"occupied", true}},
  })}});
  server.send(runtime, {{"event", "windows"}, {"data", nlohmann::json::array({
      {{"id", "w1"}, {"workspace", "HDMI-A-1:2"}, {"app_id", "a"}, {"title", "One"}},
  })}});
  const auto places = backend.workspacesForWindow("w1");
  TEST_CHECK(places.size() == 3 && backend.workspacesForWindow("w2").empty());
  TEST_CHECK(places[0].name == "Mail" && places[0].output == "HDMI-A-1" && !places[0].current);
  TEST_CHECK(places[1].name.empty() && places[1].position == 2 && places[1].current);
  TEST_CHECK(places[2].output == "DP-1");
  // The move names the window, so it never touches the focused one.
  std::string moved;
  std::thread reply([&] { moved = server.answer({{"ok", nullptr}}); });
  TEST_CHECK(backend.moveWindowToWorkspace("w1", places[0]));
  reply.join();
  TEST_CHECK(moved.contains("window-move-to-workspace-silent:1/HDMI-A-1/w1"));

  // A line reports the slide on its own output only.
  server.send(runtime, slide("DP-1", "tracking", 0.25));
  const auto tracking = backend.workspaceSlide("DP-1");
  TEST_CHECK(tracking.has_value());
  TEST_CHECK(tracking->phase == WorkspaceSlide::Phase::Tracking);
  TEST_CHECK(tracking->from == "DP-1:1" && tracking->to == "DP-1:2");
  TEST_CHECK(tracking->progress == 0.25 && tracking->timeMs == 1000.0);
  TEST_CHECK(!backend.workspaceSlide("HDMI-A-1").has_value());
  TEST_CHECK(changes == 1);
  server.send(runtime, slide("DP-1", "settling", 0.5));
  TEST_CHECK(backend.workspaceSlide("DP-1")->phase == WorkspaceSlide::Phase::Settling);

  // Another output's idle line leaves this slide alone; its own idle line ends it.
  server.send(runtime, slide("HDMI-A-1", "idle", 0.0));
  TEST_CHECK(backend.workspaceSlide("DP-1").has_value());
  server.send(runtime, slide("DP-1", "idle", 0.0));
  TEST_CHECK(!backend.workspaceSlide("DP-1").has_value());

  // An output that leaves mid-slide takes its slide with it, idle line or not.
  server.send(runtime, slide("DP-1", "settling", 0.5));
  server.send(runtime, slide("HDMI-A-1", "settling", 0.5));
  changes = 0;
  server.send(runtime, outputs({"HDMI-A-1"}));
  TEST_CHECK(!backend.workspaceSlide("DP-1").has_value());
  TEST_CHECK(backend.workspaceSlide("HDMI-A-1").has_value());
  TEST_CHECK(changes == 1);

  // A lost stream ends every slide.
  changes = 0;
  checkStreamCommands(server, runtime);
  TEST_CHECK(!backend.workspaceSlide("HDMI-A-1").has_value());
  TEST_CHECK(changes == 1);
  checkWorkAreaRetry(server, runtime);

  backend.setSlideChangeCallback({});
  return 0;
}
