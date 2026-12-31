#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace ipc {
  struct Peer;
}

namespace andromeda {

  // What a client connection may bind among the privileged globals (capture, the input method, input injection, window
  // lists, output control, the shell and lock protocols), decided once per connection from its binary. The clipboard
  // managers are not among them: see dataControlAllowed. Hygiene, not a boundary: a same-uid process can defeat any
  // identity; sandboxed clients never get a grant.
  enum class Grant : uint8_t { None, Shell, Greeter, Portal, Link, InputMethod, User, Test };

  [[nodiscard]] bool privilegedGlobal(std::string_view interface);

  // A non-privileged global is always allowed.
  [[nodiscard]] bool grantAllows(Grant grant, std::string_view interface);

  struct TrustInputs {
    // The client's binary, " (deleted)" already stripped; empty when the identity could not be read.
    std::string_view exe;
    bool greeterMode = false;
    // Binaries the user granted in Settings > Privacy.
    std::span<const std::string> userBinaries;
    // `--trust-binary` paths; one ending in '/' trusts every binary under it.
    std::span<const std::string> testBinaries;
  };

  [[nodiscard]] Grant grantFor(const TrustInputs& in);

  // The agent service: the one program that may call the provider's internal actions, which read windows and click and
  // type in them. It asks the user first; nothing else that calls them would.
  [[nodiscard]] bool isAgentService(std::string_view exe, std::span<const std::string> testBinaries);

  // Rule CB1, the one place it is stated: a client may use data-control (see the selections, receive their content,
  // set them) iff
  //  (a) its grant includes the clipboard (shell, test, portal, link, user grants), or
  //  (b) its app group is known and equals the app group of the client owning the seat's keyboard focus.
  // The app group is the app id of the client's systemd unit (appIdFromSystemdUnit), or, when that unit names none (a
  // terminal tab's own scope), of the unit of its first ancestor outside it; empty means unknown and never matches, so
  // a program outside any app unit, or when no client has the focus, is denied by (b).
  // The data-control globals themselves are shown to every client; this rule decides each request.
  [[nodiscard]] bool dataControlGlobal(std::string_view interface);
  [[nodiscard]] bool dataControlAllowed(Grant grant, std::string_view appGroup, std::string_view focusedAppGroup);

  // `andromeda --trust-binary <path>`: dev and test runs grant their own builds and tools; never config.
  void addTestBinary(std::string path);
  [[nodiscard]] std::span<const std::string> testBinaries();

  // /proc/<pid>/exe text of a process whose binary was replaced or deleted ends in " (deleted)".
  [[nodiscard]] std::string_view stripDeleted(std::string_view exe);

  // The binary of the process behind a socket, as TrustInputs::exe takes it.
  [[nodiscard]] std::string peerBinary(const ipc::Peer& peer);

} // namespace andromeda
