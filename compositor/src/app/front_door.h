#pragma once

#include <memory>

namespace andromeda {

  class FrontDoor;
  class Server;

  // The control socket and the action table of `server`.
  [[nodiscard]] std::unique_ptr<FrontDoor> makeFrontDoor(Server& server);

} // namespace andromeda
