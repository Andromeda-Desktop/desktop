#pragma once

#include <cstdint>
#include <functional>
#include <optional>

namespace andromeda::bus {

  class Client;

  // The compositor's owner of D-Bus caller identity (AR8), busCaller for its sd-bus. Asks who holds the unique name
  // `sender`: `answer` runs once, with the pid of a live process the bus vouches for by pidfd, or nullopt. False, and
  // no answer, when the question cannot be sent.
  [[nodiscard]] bool askCaller(
      Client& client, const char* sender, std::function<void(std::optional<std::uint32_t>)> answer
  );

  // A pidfd's process has not exited.
  [[nodiscard]] bool processAlive(int pidfd);

} // namespace andromeda::bus
