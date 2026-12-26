#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct DesktopAction;
struct DesktopEntry;

namespace desktop_entry_launch {

  // Optional per-gesture receipt. Workers never own or call a UI object. A bus reply, appd PID
  // or transient-unit submission is NOT proof of a window: only the compositor can confirm that.
  struct Attempt {
    using Clock = std::chrono::steady_clock;
    enum class Stage { Waiting, Join, Focus, Bus, BusAccepted, Process, ProcessAccepted, Unconfirmed, NotSent };
    const std::uint64_t id;
    const Clock::time_point deadline;
    std::atomic<Stage> stage{Stage::Waiting};
    // Invalidate work still queued on the worker or waiting for a definite negative reply.
    // An already submitted call is not revocable, and remains independently observable.
    std::atomic<bool> retired{false};

    Attempt(std::uint64_t requestId, Clock::time_point expires) : id(requestId), deadline(expires) {}
    [[nodiscard]] bool begin(Stage next, Clock::time_point now = Clock::now()) {
      if (retired.load() || now >= deadline) {
        stage = Stage::NotSent;
        return false;
      }
      stage = next;
      return true;
    }
    void accepted(Stage pending, Stage ack) {
      // An async service failure may race the synchronous submission return.
      (void)stage.compare_exchange_strong(pending, ack);
    }
  };

  // Only a definitive rejection before the request was adopted permits Exec. A timeout,
  // disconnect or arbitrary application error might already have had a side effect.
  [[nodiscard]] constexpr bool mayFallbackToExec(std::string_view name) {
    return name == "org.freedesktop.DBus.Error.ServiceUnknown" || name == "org.freedesktop.DBus.Error.NameHasNoOwner"
        || name == "org.freedesktop.DBus.Error.UnknownObject" || name == "org.freedesktop.DBus.Error.UnknownInterface"
        || name == "org.freedesktop.DBus.Error.UnknownMethod" || name == "dev.andromeda.Application.Quitting";
  }

  struct LaunchOptions {
    std::string activationToken;
    bool runAsSystemdService = false;
    std::string customCommand;
    // When true, try org.freedesktop.Application Activate/ActivateAction before Exec.
    bool dbusActivatable = false;
    // Desktop-file id (stem) used as the D-Bus well-known name; required when dbusActivatable.
    std::string dbusAppId;
    // Empty → Activate; otherwise ActivateAction(action_name, ...).
    std::string desktopActionId;
    // ActivateAction's parameters, as strings; a command line cannot carry them, so Exec gets none.
    std::vector<std::string> actionArguments;
    std::shared_ptr<Attempt> attempt;
    // Start on the fast graphics card this once. Otherwise the app's saved choice decides (system/app_graphics.h).
    bool fastGraphics = false;
  };

  struct PrepareOptions {
    std::vector<std::string> terminalCandidates;
    bool useSystemTerminalDiscovery = true;
  };

  struct PreparedCommand {
    std::vector<std::string> args;
  };

  [[nodiscard]] std::optional<PreparedCommand>
  prepareCommand(std::string_view exec, bool terminal, const PrepareOptions& options = {});

  // Launches the configured MIME handler without passing a file or URI; its window activates with `activationToken`.
  [[nodiscard]] bool launchDefaultForMimeType(std::string_view mimeType, const std::string& activationToken);

  // Whether the app always starts on the fast graphics card. Empty when there is nothing to choose: the computer has one
  // card, or the entry runs in a terminal or only over D-Bus. Menus show their graphics card rows only with a value.
  [[nodiscard]] std::optional<bool> startsOnFastGraphics(const DesktopEntry& entry);
  void setStartsOnFastGraphics(const DesktopEntry& entry, bool fast);

  // True means queued or submitted. It never confirms that the target displayed a window.
  [[nodiscard]] bool launchEntry(const DesktopEntry& entry, const LaunchOptions& options = {});

  [[nodiscard]] bool launchAction(
      const DesktopAction& action, std::string_view appName, std::string_view workingDir, bool terminal,
      const LaunchOptions& options = {}
  );

} // namespace desktop_entry_launch
