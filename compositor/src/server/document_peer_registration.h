#pragma once

#include <string>
#include <string_view>

// Opaque, surface-scoped rendezvous, never an activation token. Its owner
// returns it over the authenticated warm app bus method. Lookup may identify
// an exact receiver root but cannot itself focus, move, or open a window.
namespace andromeda::document_peer {

  [[nodiscard]] std::string createRegistration();
  [[nodiscard]] bool validRegistration(std::string_view registration);

} // namespace andromeda::document_peer
