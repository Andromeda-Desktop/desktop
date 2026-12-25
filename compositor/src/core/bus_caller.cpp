#include "core/bus_caller.h"

#include "core/loop_bus.h"
#include "protocols/bus_names.h"

#include <poll.h>
#include <string_view>
#include <systemd/sd-bus.h>
#include <utility>

namespace andromeda::bus {

  namespace {

    std::optional<std::uint32_t> vouchedPid(sd_bus_message* reply) {
      if (reply == nullptr || sd_bus_message_is_method_error(reply, nullptr) != 0) {
        return std::nullopt;
      }
      std::uint32_t pid = 0;
      int pidfd = -1; // the message's
      const bool read = readDict(reply, [&](std::string_view name) {
        if (name == "ProcessID") {
          return sd_bus_message_read(reply, "v", "u", &pid) >= 0;
        }
        if (name == "ProcessFD") {
          return sd_bus_message_read(reply, "v", "h", &pidfd) >= 0;
        }
        return false;
      });
      if (!read || pid == 0 || pidfd < 0 || !processAlive(pidfd)) {
        return std::nullopt;
      }
      return pid;
    }

  } // namespace

  bool processAlive(int pidfd) {
    pollfd exited{.fd = pidfd, .events = POLLIN, .revents = 0};
    return pidfd >= 0 && poll(&exited, 1, 0) == 0;
  }

  bool askCaller(Client& client, const char* sender, std::function<void(std::optional<std::uint32_t>)> answer) {
    sd_bus_message* query = nullptr;
    int r = client.get() == nullptr
        ? -1
        : sd_bus_message_new_method_call(
              client.get(), &query, busname::kDaemon, busname::kDaemonPath, busname::kDaemon, "GetConnectionCredentials"
          );
    if (r >= 0) {
      r = sd_bus_message_append(query, "s", sender);
    }
    const bool sent = r >= 0 && client.call(query, [answer = std::move(answer)](sd_bus_message* reply) {
      answer(vouchedPid(reply));
    });
    sd_bus_message_unref(query);
    return sent;
  }

} // namespace andromeda::bus
