#include "compositors/andromeda/andromeda_output_backend.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

using compositors::andromeda::AndromedaRuntime;

namespace {

  // A stand-in compositor socket: answers each request line with one reply line, then closes the connection.
  class Server {
  public:
    Server() {
      char directory[] = "/var/tmp/noctalia-physical-test-XXXXXX";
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
      close(m_fd);
      unlink(m_path.c_str());
      rmdir(m_directory.c_str());
    }
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // Runs `ask` on the test thread while a helper thread serves the one request it makes.
    template <typename Ask> auto answer(const nlohmann::json& reply, Ask ask) {
      std::thread serving([this, &reply] {
        pollfd ready{.fd = m_fd, .events = POLLIN, .revents = 0};
        TEST_CHECK(poll(&ready, 1, 3000) == 1);
        const int client = accept4(m_fd, nullptr, nullptr, SOCK_CLOEXEC);
        TEST_CHECK(client >= 0);
        std::string request;
        while (!request.contains('\n')) {
          char data[512];
          const auto size = recv(client, data, sizeof(data), 0);
          TEST_CHECK(size > 0);
          request.append(data, static_cast<std::size_t>(size));
        }
        TEST_CHECK(nlohmann::json::parse(request).at("cmd") == "outputs");
        const std::string text = reply.dump() + "\n";
        TEST_CHECK(send(client, text.data(), text.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(text.size()));
        close(client);
      });
      const auto result = ask();
      serving.join();
      return result;
    }

  private:
    std::string m_directory;
    std::string m_path;
    int m_fd = -1;
  };

  nlohmann::json output(const char* name, bool physical) {
    nlohmann::json entry = nlohmann::json::object();
    entry["name"] = name;
    entry["physical"] = physical;
    return entry;
  }

  nlohmann::json outputs(std::initializer_list<nlohmann::json> list) {
    nlohmann::json reply = nlohmann::json::object();
    reply["ok"] = nlohmann::json::array();
    for (const auto& entry : list) {
      reply["ok"].push_back(entry);
    }
    return reply;
  }

  nlohmann::json error(const char* text) {
    nlohmann::json reply = nlohmann::json::object();
    reply["err"] = text;
    return reply;
  }

  nlohmann::json screen(const char* name, int x, int usableY, int usableWidth, int usableHeight) {
    return {
        {"name", name},
        {"position", {{"x", x}, {"y", 0}}},
        {"usable_area", {{"x", x}, {"y", usableY}, {"width", usableWidth}, {"height", usableHeight}}},
    };
  }

  // Work areas come from the stream alone; a relayout follows each report that differs from the one before.
  void checkWorkAreas(AndromedaRuntime& runtime) {
    AndromedaOutputBackend backend(runtime);
    int relayouts = 0;
    backend.setOutputWorkAreaChangeCallback([&relayouts] { ++relayouts; });
    TEST_CHECK(!backend.outputWorkAreas().has_value());

    // A disabled output reports an empty usable area and is left out.
    const auto report = nlohmann::json::array({screen("DP-1", 1920, 48, 1280, 672), screen("DP-2", 0, 0, 0, 0)});
    backend.handleEvent("outputs", report);
    TEST_CHECK(relayouts == 1);
    const std::unordered_map<std::string, OutputWorkArea> expected{{"DP-1", {0, 48, 1280, 672}}};
    TEST_CHECK(backend.outputWorkAreas() == expected);

    backend.handleStreamReset();
    TEST_CHECK(backend.outputWorkAreas() == expected);
    backend.handleEvent("outputs", report);
    TEST_CHECK(relayouts == 1);

    backend.handleEvent("outputs", nlohmann::json::array({screen("DP-1", 1920, 0, 1280, 720)}));
    TEST_CHECK(relayouts == 2);
  }

} // namespace

TEST_MAIN(andromeda_physical_displays) {
  Server server;
  AndromedaRuntime runtime;
  const auto drives = [&runtime] { return compositors::andromeda::drivesPhysicalDisplays(runtime); };

  TEST_CHECK(server.answer(outputs({output("DP-1", true)}), drives));
  TEST_CHECK(server.answer(outputs({output("HEADLESS-1", false), output("DP-1", true)}), drives));

  TEST_CHECK(!server.answer(outputs({output("HEADLESS-1", false)}), drives));
  TEST_CHECK(!server.answer(outputs({output("WL-1", false), output("HEADLESS-2", false)}), drives));
  TEST_CHECK(!server.answer(outputs({}), drives));
  // A compositor that predates the field.
  nlohmann::json old = output("DP-1", true);
  old.erase("physical");
  TEST_CHECK(!server.answer(outputs({old}), drives));
  TEST_CHECK(!server.answer(error("unknown command: outputs"), drives));
  // Last: the backend opens an event stream on the socket, which the requests above must not meet.
  checkWorkAreas(runtime);
  return EXIT_SUCCESS;
}
