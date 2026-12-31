#pragma once

#include "compositor_actions.h"

#include <expected>
#include <string_view>
#include <vector>

namespace andromeda {

  struct PolicyContext;
  class View;

  // What an agent's input and marks ask of the provider. ProviderContext implements it.
  class ProviderPort {
  public:
    ProviderPort(const ProviderPort&) = delete;
    ProviderPort& operator=(const ProviderPort&) = delete;

    [[nodiscard]] virtual const PolicyContext& policy() const = 0;
    virtual std::vector<idl::Window> windows() = 0;
    virtual std::expected<View*, idl::Error> resolveWindow(const idl::Id& id, std::string_view example) = 0;
    virtual idl::Window windowEntry(const View& view) = 0;
    // Runs the existing msg action `binds` with `arg`, as `andromeda msg <binds>:<arg>` does.
    virtual std::expected<void, idl::Error>
    runBound(std::string_view binds, std::string_view arg, std::string_view example) = 0;

  protected:
    ProviderPort() = default;
    ~ProviderPort() = default;
  };

} // namespace andromeda
