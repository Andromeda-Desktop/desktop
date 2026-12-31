#pragma once

#include "protocols/relay_proxy.h"

namespace andromeda {

  // What an app started now gets for andromeda-proxy, from the address file in this session's runtime directory.
  [[nodiscard]] relay_proxy::Environment relayProxyEnvironment();

} // namespace andromeda
