// GreetdClient against a greetd on this test's socket: requests, replies in pieces, closes and reconnects in random order.
#include "greeter/greetd_client.h"
#include "tests/test_check.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <nlohmann/json.hpp>
#include <random>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace {

  using json = nlohmann::json;

  struct Reply {
    GreetdResponseType type = GreetdResponseType::Success;
    GreetdAuthMessageType authType = GreetdAuthMessageType::Visible;
    GreetdErrorType errorType = GreetdErrorType::Error;
    std::string text;
    bool bad = false;
    std::size_t end = 0; // it can be read once the connection has carried this many bytes
  };

  struct World {
    World(std::string socketPath, int listenerFd) : path(std::move(socketPath)), listener(listenerFd) {}
    ~World() {
      if (server >= 0) {
        ::close(server);
      }
    }
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    std::string path;
    int listener = -1;
    GreetdClient client;
    // greetd's end of the current connection.
    int server = -1;
    std::string unsent;
    std::size_t queued = 0;
    std::size_t sent = 0;
    std::deque<Reply> replies;
    bool connected = false;
    bool lost = false;
    bool pending = false;
    bool serverGone = false;
    bool broken = false;
    int tag = 0;

    void connect() {
      if (connected) {
        return;
      }
      if (server >= 0) {
        ::close(server);
      }
      TEST_CHECK(client.connect(path));
      server = ::accept(listener, nullptr, nullptr);
      TEST_CHECK(server >= 0);
      unsent.clear();
      replies.clear();
      queued = 0;
      sent = 0;
      connected = true;
      lost = false;
      serverGone = false;
      broken = false;
    }

    void drop() {
      connected = false;
      lost = true;
      pending = false;
      replies.clear();
    }

    [[nodiscard]] std::string received() const {
      std::string all;
      std::array<char, 1024> chunk{};
      for (;;) {
        const ssize_t n = ::recv(server, chunk.data(), chunk.size(), MSG_DONTWAIT);
        if (n <= 0) {
          return all;
        }
        all.append(chunk.data(), static_cast<std::size_t>(n));
      }
    }

    void request(std::mt19937& rng) {
      static constexpr std::array<const char*, 7> kPieces{"a", "\"", "\\", "\n", "\x01", "é", " "};
      std::string data;
      for (auto length = rng() % 6; length > 0; --length) {
        data += kPieces[rng() % kPieces.size()];
      }
      const auto type = static_cast<GreetdRequestType>(rng() % 4);
      const bool free = connected && !pending;
      bool ok = false;
      switch (type) {
      case GreetdRequestType::CreateSession:
        ok = client.requestCreateSession("user");
        break;
      case GreetdRequestType::PostAuthMessageResponse:
        ok = client.requestPostAuthData(data);
        break;
      case GreetdRequestType::StartSession:
        ok = client.requestStartSession(
            {.command = "andromeda", .arguments = {"--session"}, .environment = {{.key = "K", .value = "V"}}}
        );
        break;
      case GreetdRequestType::CancelSession:
        ok = client.requestCancelSession();
        break;
      }
      TEST_CHECK(ok == (free && !serverGone));
      if (free && serverGone) {
        TEST_CHECK(client.lastError().has_value());
        drop();
        return;
      }
      if (server < 0) {
        return;
      }
      const std::string frame = received();
      if (!ok) {
        TEST_CHECK(frame.empty());
        return;
      }
      pending = true;
      std::uint32_t length = 0;
      TEST_CHECK(frame.size() >= sizeof(length));
      std::memcpy(&length, frame.data(), sizeof(length));
      TEST_CHECK(frame.size() == sizeof(length) + length);
      const json body = json::parse(frame.substr(sizeof(length)));
      TEST_CHECK(body.at("type") == greetdRequestTypeName(type));
      if (type == GreetdRequestType::PostAuthMessageResponse) {
        TEST_CHECK(data.empty() ? !body.contains("response") : body.at("response") == data);
      }
    }

    // Also a reply nobody asked for, or a second one.
    void reply(std::mt19937& rng) {
      if (server < 0 || serverGone || broken) {
        return;
      }
      Reply next;
      next.text = std::to_string(++tag);
      json body;
      switch (rng() % 8) {
      case 0:
      case 1:
        body = {{"type", "success"}};
        next.text.clear();
        break;
      case 2:
      case 3: {
        const bool auth = (rng() & 1U) != 0;
        next.type = GreetdResponseType::Error;
        next.errorType = auth ? GreetdErrorType::AuthError : GreetdErrorType::Error;
        body = {{"type", "error"}, {"error_type", auth ? "auth_error" : "error"}, {"description", next.text}};
        break;
      }
      case 4:
      case 5:
      case 6: {
        static constexpr std::array<const char*, 4> kNames{"visible", "secret", "info", "error"};
        const auto kind = rng() % kNames.size();
        next.type = GreetdResponseType::AuthMessage;
        next.authType = static_cast<GreetdAuthMessageType>(kind);
        body = {{"type", "auth_message"}, {"auth_message_type", kNames[kind]}, {"auth_message", next.text}};
        break;
      }
      default:
        next.bad = true;
        break;
      }
      const std::string payload = !next.bad ? body.dump() : (rng() & 1U) != 0 ? "{" : R"({"type":"nope"})";
      const auto length = static_cast<std::uint32_t>(payload.size());
      unsent.append(reinterpret_cast<const char*>(&length), sizeof(length));
      unsent += payload;
      queued += sizeof(length) + payload.size();
      next.end = queued;
      broken = next.bad;
      if (connected) {
        replies.push_back(std::move(next));
      }
    }

    void deliver(std::mt19937& rng) {
      if (server < 0 || unsent.empty()) {
        return;
      }
      const std::size_t size = (rng() & 1U) != 0 ? unsent.size() : 1 + rng() % unsent.size();
      const ssize_t n = ::send(server, unsent.data(), size, MSG_NOSIGNAL | MSG_DONTWAIT);
      if (n > 0) {
        sent += static_cast<std::size_t>(n);
        unsent.erase(0, static_cast<std::size_t>(n));
      }
    }

    void closeServer() {
      if (server < 0) {
        return;
      }
      // Unread requests would turn the close into a reset.
      (void)received();
      ::close(server);
      server = -1;
      unsent.clear();
      serverGone = true;
    }

    // What the greeter does when the socket is readable.
    void read() {
      while (const auto response = client.readMessage()) {
        TEST_CHECK(!replies.empty());
        const Reply next = replies.front();
        replies.pop_front();
        TEST_CHECK(!next.bad && next.end <= sent);
        TEST_CHECK(response->type == next.type);
        if (next.type == GreetdResponseType::Error) {
          TEST_CHECK(response->error.type == next.errorType && response->error.description == next.text);
        } else if (next.type == GreetdResponseType::AuthMessage) {
          TEST_CHECK(response->authMessage.type == next.authType && response->authMessage.message == next.text);
        }
        pending = false;
      }
      if (!connected) {
        TEST_CHECK(client.lastError().has_value());
        return;
      }
      TEST_CHECK(replies.empty() || replies.front().bad || replies.front().end > sent);
      const bool unusable = serverGone || (!replies.empty() && replies.front().bad && replies.front().end <= sent);
      TEST_CHECK(client.lastError().has_value() == unusable);
      if (unusable) {
        client.disconnect();
        drop();
      }
    }

    void check() const {
      TEST_CHECK(client.isConnected() == connected);
      TEST_CHECK((client.fd() >= 0) == connected);
      TEST_CHECK(client.lost() == lost);
      const int wait = client.requestPollTimeoutMs();
      TEST_CHECK(pending ? wait > 0 && wait <= 60000 : wait == -1);
      TEST_CHECK(!client.timedOutRequest().has_value());
    }
  };

} // namespace

int main() {
  const std::string path = "/tmp/greetd-client-test-" + std::to_string(::getpid());
  const int listener = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::memcpy(address.sun_path, path.c_str(), path.size());
  ::unlink(path.c_str());
  TEST_CHECK(::bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0);
  TEST_CHECK(::listen(listener, 4) == 0);

  for (std::uint32_t seed = 1; seed <= 30; ++seed) {
    std::mt19937 rng(seed);
    World world(path, listener);
    world.connect();
    for (int step = 0; step < 200; ++step) {
      switch (rng() % 18) {
      case 0:
      case 1:
      case 2:
      case 3:
        world.request(rng);
        break;
      case 4:
      case 5:
      case 6:
        world.reply(rng);
        break;
      case 7:
      case 8:
      case 9:
        world.deliver(rng);
        break;
      case 10:
      case 11:
      case 12:
        world.read();
        break;
      case 13:
        world.closeServer();
        break;
      case 14:
        world.client.disconnect();
        if (world.connected) {
          world.drop();
        }
        break;
      default:
        world.connect();
        break;
      }
      world.check();
    }
  }

  ::close(listener);
  ::unlink(path.c_str());
}
