#pragma once

#include "wlr.h"

#include <memory>

namespace andromeda {

  class OutputConfigurator;
  class Server;
  class View;

  namespace server_events {
    View* viewForToplevel(Server& server, wlr_xdg_toplevel* toplevel);
    void applyPointerConfig(wlr_input_device* device);
    std::unique_ptr<OutputConfigurator> createOutputConfigurator(Server& server);
  } // namespace server_events

} // namespace andromeda
