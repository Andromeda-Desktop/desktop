#include "core/timer_manager.h"
#include "ipc/ipc_poll_source.h"
#include "ipc/ipc_service.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace {

  std::filesystem::path makeTempDir() {
    std::string pattern = (std::filesystem::temp_directory_path() / "noctalia-ipc-service-XXXXXX").string();
    std::vector<char> buffer(pattern.begin(), pattern.end());
    buffer.push_back('\0');
    char* result = ::mkdtemp(buffer.data());
    return result != nullptr ? std::filesystem::path(result) : std::filesystem::path{};
  }

  void writeAll(int fd, std::string_view text) {
    std::size_t sent = 0;
    while (sent < text.size()) {
      const auto n = ::write(fd, text.data() + sent, text.size() - sent);
      TEST_CHECK(n > 0);
      sent += static_cast<std::size_t>(n);
    }
  }

  std::string readAll(int fd) {
    std::string response;
    char buf[1024];
    for (;;) {
      const auto n = ::read(fd, buf, sizeof(buf));
      if (n <= 0) {
        break;
      }
      response.append(buf, static_cast<std::size_t>(n));
    }
    return response;
  }

  std::string readLine(int fd) {
    std::string line;
    char c = 0;
    while (::read(fd, &c, 1) == 1 && c != '\n') {
      line += c;
    }
    return line;
  }

  int connectTo(const std::filesystem::path& socketPath) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string path = socketPath.string();
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    TEST_CHECK(::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
    return fd;
  }

  std::string sendRaw(IpcService& ipc, const std::filesystem::path& socketPath, std::string_view command) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    TEST_CHECK(fd >= 0);

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string path = socketPath.string();
    TEST_CHECK(path.size() < sizeof(addr.sun_path));
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);

    TEST_CHECK(::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
    writeAll(fd, command);
    TEST_CHECK(::shutdown(fd, SHUT_WR) == 0);

    ipc.dispatch();
    std::string response = readAll(fd);
    ::close(fd);
    return response;
  }

} // namespace

TEST_MAIN(ipc_service) {
  const auto runtimeDir = makeTempDir();
  TEST_CHECK(!runtimeDir.empty());
  constexpr const char* kWaylandDisplay = "noctalia-ipc-service-test";
  TEST_CHECK(::setenv("XDG_RUNTIME_DIR", runtimeDir.c_str(), 1) == 0);
  TEST_CHECK(::setenv("WAYLAND_DISPLAY", kWaylandDisplay, 1) == 0);

  IpcService ipc;
  constexpr noctalia::cli::Command nonMsgCommand{"not-msg", {}, {}, {}, {}, {}, {}, false};
  ipc.bind(nonMsgCommand, [](const std::string&) { return "unexpected\n"; });
  TEST_CHECK(!ipc.hasHandler("not-msg"));

  ipc.bind(noctalia::cli::msg::panelToggle, [](const std::string& args) { return "visible:" + args + "\n"; });
  ipc.bind(
      noctalia::cli::msg::status, [](const std::string& args) { return "status:" + args + "\n"; },
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );

  TEST_CHECK(ipc.execute("panel-toggle ok") == "visible:ok\n");
  TEST_CHECK(ipc.execute("status ok") == "status:ok\n");
  TEST_CHECK(ipc.execute("panel-toggle line1\nline2\nline3") == "visible:line1\nline2\nline3\n");

  // Metadata is sourced from the CLI schema, while hasHandler() agrees with execute() dispatch.
  {
    const auto infos = ipc.handlers();
    TEST_CHECK(infos.size() == 2);
    const auto visible = std::ranges::find(infos, "panel-toggle", &IpcService::HandlerInfo::command);
    TEST_CHECK(visible != infos.end());
    TEST_CHECK(visible->args == "<id> [context]");
    TEST_CHECK(visible->signature() == "panel-toggle <id> [context]");
    TEST_CHECK(visible->actionEditorVisibility == IpcService::ActionEditorVisibility::Shown);
    TEST_CHECK(
        visible->description
        == "Toggle a panel by id, optionally with context (e.g. launcher /emo, control-center detail-sound)"
    );

    const auto status = std::ranges::find(infos, "status", &IpcService::HandlerInfo::command);
    TEST_CHECK(status != infos.end());
    TEST_CHECK(status->args.empty());
    TEST_CHECK(status->actionEditorVisibility == IpcService::ActionEditorVisibility::Hidden);
    TEST_CHECK(status->description == "Print current state as JSON");
    TEST_CHECK(ipc.hasHandler("panel-toggle"));
    TEST_CHECK(ipc.hasHandler("status"));
    TEST_CHECK(!ipc.hasHandler("no-such-command"));
  }

  // Action-editor visibility does not affect execution or help output.
  {
    ipc.bind(
        noctalia::cli::msg::logLevelStatus, [](const std::string&) { return "state\n"; },
        IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
    );
    TEST_CHECK(ipc.execute("log-level-status") == "state\n");
    TEST_CHECK(ipc.hasHandler("log-level-status"));

    const auto infos = ipc.handlers();
    const auto query = std::ranges::find(infos, "log-level-status", &IpcService::HandlerInfo::command);
    TEST_CHECK(query != infos.end());
    TEST_CHECK(query->actionEditorVisibility == IpcService::ActionEditorVisibility::Hidden);
    TEST_CHECK(ipc.execute("--help").contains("log-level-status"));

    const auto visible = std::ranges::find(infos, "panel-toggle", &IpcService::HandlerInfo::command);
    TEST_CHECK(visible != infos.end());
    TEST_CHECK(visible->actionEditorVisibility == IpcService::ActionEditorVisibility::Shown);
  }

  // A cycling command runs like any other, but declares that a scroll flick should move one
  // position rather than one per notch.
  {
    ipc.bindCycle(noctalia::cli::msg::workspaceSwitch, [](const std::string&) { return "moved\n"; });
    TEST_CHECK(ipc.execute("workspace-switch next") == "moved\n");
    TEST_CHECK(ipc.handlerCycles("workspace-switch"));
    TEST_CHECK(!ipc.handlerCycles("panel-toggle"));
    TEST_CHECK(!ipc.handlerCycles("no-such-command"));

    const auto infos = ipc.handlers();
    const auto cycle = std::ranges::find(infos, "workspace-switch", &IpcService::HandlerInfo::command);
    TEST_CHECK(cycle != infos.end());
    TEST_CHECK(cycle->cycles);
    TEST_CHECK(cycle->actionEditorVisibility == IpcService::ActionEditorVisibility::Shown);
  }

  // `exec` and `none` are reserved by the bar widget action grammar and must never become
  // IPC commands, or a binding would resolve to two different things.
  TEST_CHECK(!ipc.hasHandler("exec"));
  TEST_CHECK(!ipc.hasHandler("none"));

  // The invocation context is empty unless a scope is active, and scopes nest.
  {
    TEST_CHECK(!ipc.invocationContext().has_value());
    const IpcService::InvocationScope outer(ipc, IpcInvocationContext{.widgetName = "media", .barName = "default"});
    TEST_CHECK(ipc.invocationContext().has_value());
    TEST_CHECK(ipc.invocationContext()->widgetName == "media");
    {
      const IpcService::InvocationScope inner(ipc, IpcInvocationContext{.widgetName = "clock"});
      TEST_CHECK(ipc.invocationContext()->widgetName == "clock");
      const IpcService::InvocationScope cleared(ipc, std::nullopt);
      TEST_CHECK(!ipc.invocationContext().has_value());
    }
    TEST_CHECK(ipc.invocationContext()->widgetName == "media");
    TEST_CHECK(ipc.invocationContext()->barName == "default");
  }
  TEST_CHECK(!ipc.invocationContext().has_value());

  const std::string help = ipc.execute("--help");
  TEST_CHECK(help.contains("panel-toggle <id> [context]"));
  TEST_CHECK(help.contains("Toggle a panel by id"));
  TEST_CHECK(help.contains("status"));
  TEST_CHECK(help.contains("Print current state as JSON"));

  ipc.bind(noctalia::cli::msg::panelToggle, [](const std::string&) { return "replaced\n"; });
  TEST_CHECK(ipc.execute("panel-toggle") == "replaced\n");
  const std::string updatedHelp = ipc.execute("--help");
  TEST_CHECK(updatedHelp.contains("panel-toggle <id> [context]"));
  TEST_CHECK(updatedHelp.contains("Toggle a panel by id"));

  TEST_CHECK(ipc.start());
  const auto socketPath = runtimeDir / ("andromeda-shell-" + std::string(kWaylandDisplay) + ".sock");
  struct stat socketStat{};
  TEST_CHECK(::stat(socketPath.c_str(), &socketStat) == 0);
  TEST_CHECK((socketStat.st_mode & 0777) == 0600);
  TEST_CHECK(sendRaw(ipc, socketPath, "status line1\nline2\nline3") == "status:line1\nline2\nline3\n");

  // --json wraps every reply; a handler may add structured data.
  {
    ipc.bind(noctalia::cli::msg::wifiStatus, [&ipc](const std::string&) {
      ipc.setReplyData({{"enabled", true}});
      return std::string("on\n");
    });
    const auto reply = nlohmann::json::parse(ipc.execute("--json wifi-status"));
    TEST_CHECK(reply["ok"] == true && reply["text"] == "on" && reply["data"]["enabled"] == true);
    const auto plain = nlohmann::json::parse(ipc.execute("--json status x"));
    TEST_CHECK(plain["ok"] == true && plain["text"] == "status:x" && plain["data"].is_null());
    TEST_CHECK(nlohmann::json::parse(ipc.execute("--json no-such-command"))["ok"] == false);
    TEST_CHECK(ipc.execute("wifi-status") == "on\n");
  }

  // subscribe keeps the connection (the client half-closed it after the request, as the real client does) and gets
  // only its topics; a peer that closes is dropped on the next poll.
  {
    IpcPollSource source(ipc);
    const auto pollOnce = [&source] {
      std::vector<pollfd> fds;
      const std::size_t start = source.addPollFds(fds);
      TEST_CHECK(::poll(fds.data(), fds.size(), 50) >= 0);
      source.dispatch(fds, start);
    };
    TEST_CHECK(sendRaw(ipc, socketPath, "subscribe bogus").starts_with("error: unknown topic 'bogus'"));
    TEST_CHECK(nlohmann::json::parse(sendRaw(ipc, socketPath, "--json subscribe bogus"))["ok"] == false);
    TEST_CHECK(nlohmann::json::parse(sendRaw(ipc, socketPath, "--json subscribe bogus\xff"))["ok"] == false);
    const int fd = connectTo(socketPath);
    writeAll(fd, "subscribe media");
    TEST_CHECK(::shutdown(fd, SHUT_WR) == 0);
    pollOnce();
    TEST_CHECK(nlohmann::json::parse(readLine(fd))["subscribed"] == nlohmann::json({"media"}));
    pollOnce();
    TEST_CHECK(ipc.subscriberFds().size() == 1);
    ipc.publish("network", {{"wifi", false}});
    ipc.publish("media", {{"title", "x\xff"}});
    const auto event = nlohmann::json::parse(readLine(fd));
    TEST_CHECK(event["topic"] == "media" && event["data"]["title"].get<std::string>().starts_with("x"));
    char extra = 0;
    TEST_CHECK(::recv(fd, &extra, 1, MSG_DONTWAIT) < 0);
    ::close(fd);
    pollOnce();
    TEST_CHECK(ipc.subscriberFds().empty());
  }

  // Out of descriptors, a client stays queued: the server stops watching for it, then answers it.
  {
    IpcPollSource source(ipc);
    const auto turn = [&source] {
      std::vector<pollfd> fds;
      const std::size_t start = source.addPollFds(fds);
      const int ready = ::poll(fds.data(), fds.size(), 0);
      source.dispatch(fds, start);
      return ready;
    };
    const int fd = connectTo(socketPath);
    writeAll(fd, "status waiting");
    TEST_CHECK(::shutdown(fd, SHUT_WR) == 0);
    rlimit normal{};
    TEST_CHECK(::getrlimit(RLIMIT_NOFILE, &normal) == 0);
    const int lowest = ::dup(0);
    ::close(lowest);
    const rlimit none{.rlim_cur = static_cast<rlim_t>(lowest), .rlim_max = normal.rlim_max};
    TEST_CHECK(::setrlimit(RLIMIT_NOFILE, &none) == 0);
    TEST_CHECK(turn() == 1);
    TEST_CHECK(turn() == 0);
    TEST_CHECK(::setrlimit(RLIMIT_NOFILE, &normal) == 0);
    TimerManager::instance().tickAt(std::chrono::steady_clock::now() + ipc::kAcceptRest);
    TEST_CHECK(turn() == 1);
    TEST_CHECK(readAll(fd) == "status:waiting\n");
    ::close(fd);
  }

  TEST_CHECK(::unsetenv("XDG_RUNTIME_DIR") == 0);
  IpcService noRuntime;
  TEST_CHECK(!noRuntime.start());
  return 0;
}
