#pragma once

#include <cstdint>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

namespace andromeda {

  class Output;
  class WorkspaceGroup;
  enum class KeybindAction;
  struct Keybind;

  // What Server asks of the control socket and the actions, which are built on Server and so sit above it.
  class FrontDoor {
  public:
    enum class Notice : uint8_t {
      // What subscribers watch changed.
      Theme,
      Overview,
      KeyboardLayout,
      Windows,
      Workspaces,
      Submap,
      ScreenCast,
      Layers,
      Outputs,
      // A hidden window's commit draws no frame, yet it can answer the last configure a settle waits for.
      ViewCommitted,
      // A settle input cleared without a commit or a frame (the effect-selection idle, a window entering a settled
      // configure state such as suspended).
      SettleInputCleared,
      // Configured output work ended on an output.
      ConfiguredWork,
    };

    FrontDoor() = default;
    virtual ~FrontDoor() = default;
    FrontDoor(const FrontDoor&) = delete;
    FrontDoor& operator=(const FrontDoor&) = delete;

    // Opens the control socket. Before that, and after close, notices go nowhere; the login screen never opens it.
    virtual void listen(const std::string& waylandSocketName) = 0;
    virtual void close() = 0;
    // Listens again at the socket path after its file was deleted; false when the path is taken or binding fails.
    virtual bool rebind() = 0;
    virtual void notify(Notice notice) = 0;
    // One line per output frame while `group` slides, then one idle line when the slide ends.
    virtual void notifyWorkspaceSlide(const WorkspaceGroup& group, double nowMsec) = 0;
    // End of an output frame: answers frame waits once every output has drawn one.
    virtual void notifyOutputFrame(const Output& output) = 0;

    // Runs an action written as text, and answers as the control socket does.
    [[nodiscard]] virtual nlohmann::json runMessage(std::string_view action) = 0;
    [[nodiscard]] virtual bool hasAction(KeybindAction action) const = 0;
    virtual bool runAction(const Keybind& bind, std::string* error) = 0;
    // The window list as the control socket shows it.
    [[nodiscard]] virtual nlohmann::json windows() = 0;
  };

} // namespace andromeda
