#include "system/desktop_entry_launch.h"
#include "protocols/bus_names.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "core/shared_worker.h"
#include "dbus/bus_thread.h"
#include "dbus/name_owner_watch.h"
#include "core/process/process.h"
#include "system/app_graphics.h"
#include "app_catalog/desktop_entry.h"
#include "system/launch_context.h"
#include "system/launch_files.h"
#include "system/terminal_launch.h"
#include "util/file_utils.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <gio/gio.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("desktop_entry_launch");

  std::string decodeDesktopStringValue(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
      if (value[i] == '\\' && i + 1 < value.size()) {
        const char next = value[i + 1];
        if (next == '\\' || next == 's' || next == 'n' || next == 't' || next == 'r') {
          // https://specifications.freedesktop.org/desktop-entry/latest/value-types.html
          // https://specifications.freedesktop.org/desktop-entry-spec/latest/exec-variables.html
          result += (next == 's') ? ' ' : (next == 'n') ? '\n' : (next == 't') ? '\t' : (next == 'r') ? '\r' : '\\';
          ++i;
          continue;
        }
        // Any other \X: remove the backslash, keep X
        result += next;
        ++i;
        continue;
      }
      result += value[i];
    }
    return result;
  }

  std::string stripFieldCodes(std::string_view exec) {
    std::string result;
    result.reserve(exec.size());
    for (std::size_t i = 0; i < exec.size(); ++i) {
      if (exec[i] == '%' && i + 1 < exec.size()) {
        const char next = exec[i + 1];
        if (next == 'f'
            || next == 'F'
            || next == 'u'
            || next == 'U'
            || next == 'd'
            || next == 'D'
            || next == 'n'
            || next == 'N'
            || next == 'i'
            || next == 'c'
            || next == 'k') {
          ++i;
          if (i + 1 < exec.size() && exec[i + 1] == ' ') {
            ++i;
          }
          continue;
        }
        if (next == '%') {
          result += '%';
          ++i;
          continue;
        }
      }
      result += exec[i];
    }

    while (!result.empty() && result.back() == ' ') {
      result.pop_back();
    }

    // Strip orphaned Flatpak @@ file-forwarding markers.
    for (std::size_t pos = 0;;) {
      pos = result.find("@@u", pos);
      if (pos == std::string::npos)
        break;
      std::size_t end = result.find("@@", pos + 3);
      if (end == std::string::npos)
        break;
      bool onlyWhitespace = true;
      for (std::size_t j = pos + 3; j < end; ++j) {
        if (result[j] != ' ') {
          onlyWhitespace = false;
          break;
        }
      }
      if (onlyWhitespace) {
        result.erase(pos, end + 2 - pos);
      } else {
        pos = end + 2;
      }
    }

    return result;
  }

  std::vector<std::string> tokenize(std::string_view cmd) {
    std::vector<std::string> args;
    std::string current;
    bool inSingle = false;
    bool inDouble = false;

    for (std::size_t i = 0; i < cmd.size(); ++i) {
      const char c = cmd[i];
      if (c == '\\' && inDouble && i + 1 < cmd.size()) {
        const char next = cmd[i + 1];
        if (next == '"' || next == '`' || next == '$' || next == '\\') {
          current += next;
          ++i;
          continue;
        }
      }
      if (c == '\'' && !inDouble) {
        inSingle = !inSingle;
        continue;
      }
      if (c == '"' && !inSingle) {
        inDouble = !inDouble;
        continue;
      }
      if (c == ' ' && !inSingle && !inDouble) {
        if (!current.empty()) {
          args.push_back(std::move(current));
          current.clear();
        }
        continue;
      }
      current += c;
    }
    if (!current.empty()) {
      args.push_back(std::move(current));
    }
    return args;
  }

  bool isEnvAssignment(std::string_view arg) {
    const auto eq = arg.find('=');
    if (eq == std::string_view::npos || eq == 0 || std::isdigit(static_cast<unsigned char>(arg.front())) != 0) {
      return false;
    }
    return std::ranges::all_of(arg.substr(0, eq), [](unsigned char c) { return std::isalnum(c) != 0 || c == '_'; });
  }

  std::string expandExecutablePath(std::string_view binary) {
    if (binary.empty() || binary.front() != '~') {
      return std::string(binary);
    }
    return FileUtils::expandUserPath(std::string(binary)).string();
  }

  std::string appNameOrDefault(std::string_view appName) {
    return appName.empty() ? "desktop-entry" : std::string(appName);
  }

  std::string parseCustomCommand(const std::string& exec, const std::string& customCommand) {
    if (customCommand.empty()) {
      return exec;
    }
    constexpr std::string_view kPlaceholder = "$CMD";
    if (!customCommand.contains(kPlaceholder)) {
      kLog.warn("Custom command does not contain '$CMD': '{}'", customCommand);
    }
    std::string command = customCommand;
    for (std::size_t pos = 0; (pos = command.find(kPlaceholder, pos)) != std::string::npos; pos += exec.length()) {
      command.replace(pos, kPlaceholder.size(), exec);
    }
    return command;
  }

  // Resolves whether this launch really goes through systemd, warning once when the option is set
  // but the shell is not itself a systemd user unit: apps would then be moved out of the login
  // session the shell lives in.
  bool effectiveRunAsSystemdService(const desktop_entry_launch::LaunchOptions& options) {
    // A custom command is the user's own launch wrapper; the systemd launch is only the default.
    if (!options.runAsSystemdService || !options.customCommand.empty()) {
      return false;
    }
    if (process::runningUnderSystemdUserManager()) {
      return true;
    }
    static std::once_flag warnOnce;
    std::call_once(warnOnce, [] {
      kLog.warn(
          "launch_apps_as_systemd_services is enabled but andromeda-shell is not running under the systemd user "
          "manager (no uwsm or systemd user service); launching apps directly"
      );
    });
    return false;
  }

  std::string dbusObjectPathForAppId(std::string_view appId) {
    std::string path;
    path.reserve(appId.size() + 1);
    path.push_back('/');
    for (const char c : appId) {
      path.push_back(c == '.' ? '/' : c == '-' ? '_' : c);
    }
    return path;
  }

  std::map<std::string, sdbus::Variant> dbusPlatformData(const std::string& activationToken) {
    std::map<std::string, sdbus::Variant> platformData;
    if (!activationToken.empty()) {
      platformData.emplace("desktop-startup-id", sdbus::Variant{activationToken});
      platformData.emplace("activation-token", sdbus::Variant{activationToken});
    }
    return platformData;
  }

  using Stage = desktop_entry_launch::Attempt::Stage;

  // One session-bus connection for warm launches, made on the SharedWorker at the first launch. Its event loop
  // thread keeps the set of owned well-known names (ListNames once, then NameOwnerChanged), so a launch needs no
  // connect and no NameHasOwner round trip.
  class LaunchBus {
  public:
    // Null when the session bus is unreachable. SharedWorker thread only.
    static LaunchBus* instance() {
      static const std::unique_ptr<LaunchBus> bus = create();
      return bus.get();
    }

    bool owned(const std::string& name) {
      const std::lock_guard lock(m_mutex);
      return m_owned.contains(name);
    }

    // SharedWorker thread only. `missing` runs on the bus thread when the app did not take the launch.
    void activate(const desktop_entry_launch::LaunchOptions& options, std::function<void()> missing) {
      constexpr auto kIface = "org.freedesktop.Application";
      // As the forward in andromeda-app-kit: under load a running app can take seconds to open its window.
      constexpr auto kActivateTimeout = std::chrono::seconds(5);
      std::optional<sdbus::AsyncMethodInvoker> call;
      try {
        auto& proxy = m_apps[options.dbusAppId];
        if (proxy == nullptr) {
          proxy = sdbus::createProxy(
              *m_connection, sdbus::ServiceName{options.dbusAppId},
              sdbus::ObjectPath{dbusObjectPathForAppId(options.dbusAppId)}
          );
        }
        call.emplace(proxy->callMethodAsync(options.desktopActionId.empty() ? "Activate" : "ActivateAction"));
        call->onInterface(kIface).withTimeout(kActivateTimeout);
        const auto platformData = dbusPlatformData(options.activationToken);
        if (options.desktopActionId.empty()) {
          call->withArguments(platformData);
        } else {
          std::vector<sdbus::Variant> arguments;
          for (const std::string& argument : options.actionArguments) {
            arguments.emplace_back(argument);
          }
          call->withArguments(options.desktopActionId, arguments, platformData);
        }
      } catch (const sdbus::Error& error) {
        if (!missing) {
          kLog.warn("dbus activation of '{}' failed: {}", options.dbusAppId, error.getMessage());
          if (options.attempt) options.attempt->stage = Stage::NotSent;
          return;
        }
        kLog.warn("dbus activation of '{}' could not be prepared ({}); falling back to Exec",
                  options.dbusAppId, error.getMessage());
        missing();
        return;
      }

      auto onReply = [appId = options.dbusAppId, attempt = options.attempt,
                      missing = std::move(missing)](std::optional<sdbus::Error> error) {
        if (!error) {
          if (attempt) attempt->accepted(Stage::Bus, Stage::BusAccepted);
          return;
        }
        if (missing && desktop_entry_launch::mayFallbackToExec(error->getName())) {
          kLog.debug("dbus activation of '{}' found no app ({}); falling back to Exec",
                     appId, std::string_view(error->getName()));
          missing();
        } else {
          if (attempt) attempt->accepted(Stage::Bus, Stage::Unconfirmed);
          kLog.warn("dbus activation of '{}' did not finish: {}", appId, error->what());
        }
      };
      if (options.attempt && !options.attempt->begin(Stage::Bus)) return;
      try {
        (void)call->uponReplyInvoke(std::move(onReply));
      } catch (const sdbus::Error& error) {
        // The transport may throw after submission. Never issue a second launch.
        if (options.attempt) options.attempt->accepted(Stage::Bus, Stage::Unconfirmed);
        kLog.warn("could not confirm activation of '{}': {}", options.dbusAppId, error.what());
      }
    }

  private:
    static std::unique_ptr<LaunchBus> create() {
      try {
        auto bus = std::unique_ptr<LaunchBus>(new LaunchBus());
        bus->start();
        return bus;
      } catch (const sdbus::Error& error) {
        kLog.warn("no session bus for D-Bus launches: {}", error.what());
        return nullptr;
      }
    }

    LaunchBus() = default;

    void start() {
      m_connection = sdbus::createSessionBusConnection();
      m_dbus = sdbus::createProxy(
          *m_connection, sdbus::ServiceName{busname::kDaemon}, sdbus::ObjectPath{busname::kDaemonPath}
      );
      m_ownerWatch = NameOwnerWatch::all(
          *m_connection,
          [this](const std::string& name, const std::string& /*oldOwner*/, const std::string& newOwner) {
            if (name.starts_with(':')) {
              return;
            }
            const std::lock_guard lock(m_mutex);
            if (newOwner.empty()) {
              m_owned.erase(name);
            } else {
              m_owned.insert(name);
            }
          }
      );
      m_loop = std::make_unique<BusThread>(*m_connection);
      std::vector<std::string> names;
      m_dbus->callMethod("ListNames").onInterface(busname::kDaemon).storeResultsTo(names);
      const std::lock_guard lock(m_mutex);
      for (auto& name : names) {
        if (!name.starts_with(':')) {
          m_owned.insert(std::move(name));
        }
      }
    }

    std::unique_ptr<sdbus::IConnection> m_connection;
    std::unique_ptr<BusThread> m_loop;
    std::unique_ptr<sdbus::IProxy> m_dbus;
    std::map<std::string, std::unique_ptr<sdbus::IProxy>> m_apps;
    std::mutex m_mutex;
    std::set<std::string> m_owned;
    NameOwnerWatch m_ownerWatch;
  };

  // A running D-Bus-activatable app takes the launch over the bus, with no new process; otherwise `exec` runs on the
  // main loop. True means dispatch was accepted.
  bool activateOrExec(const desktop_entry_launch::LaunchOptions& options, std::function<bool()> exec = {}) {
    if (!options.dbusActivatable || !g_application_id_is_valid(options.dbusAppId.c_str()) ||
        (exec && !options.customCommand.empty())) {
      return exec && exec();
    }
    std::function<void()> execLater;
    if (exec) {
      execLater = [exec = std::move(exec), appId = options.dbusAppId, attempt = options.attempt] {
        DeferredCall::callLater([exec, appId, attempt] {
          if (!exec()) {
            if (attempt) attempt->stage = Stage::NotSent;
            kLog.warn("launch of '{}' failed after D-Bus activation was not possible", appId);
          }
        });
      };
    }
    SharedWorker::instance().post([options, execLater = std::move(execLater)] {
      LaunchBus* bus = LaunchBus::instance();
      if (execLater && (bus == nullptr || !bus->owned(options.dbusAppId))) {
        execLater();
        return;
      }
      if (bus == nullptr) {
        kLog.warn("cannot activate '{}': no session bus", options.dbusAppId);
        if (options.attempt) options.attempt->stage = Stage::NotSent;
        return;
      }
      // A bus-only app is auto-started by this same method call if not already owned.
      bus->activate(options, execLater);
    });
    return true;
  }

  // Puts the graphics card's settings before the command, for an app that starts on the fast card. With `env` first, one
  // of Andromeda's own apps starts from scratch too: a process prepared earlier has already picked its card.
  void chooseGraphics(std::vector<std::string>& args, std::string_view appId, bool prefersFast, bool once) {
    if (!once && !app_graphics::startsOnFast(appId, prefersFast)) {
      return;
    }
    const auto card = app_graphics::fastCard();
    if (!card.has_value()) {
      return;
    }
    std::vector<std::string> settings = app_graphics::environment(*card);
    settings.insert(settings.begin(), "env"); // an Exec line's own `env` comes later, so it wins
    args.insert(args.begin(), settings.begin(), settings.end());
    kLog.info("'{}' starts on the graphics card at {} ({})", appId, card->slot, card->driver);
  }

  bool prefersFastGraphics(std::string_view appId) {
    const auto& entries = desktopEntries();
    const auto entry = std::ranges::find(entries, appId, &DesktopEntry::id);
    return entry != entries.end() && entry->prefersFastGraphics;
  }

  // The double fork copies the shell's page tables twice and waits for the exec (several ms for a large shell), so it
  // runs on the SharedWorker; the caller sees "started" and a failure is logged.
  bool launchPrepared(
      const std::vector<std::string>& args, std::string_view appName, std::string_view workingDir,
      const desktop_entry_launch::LaunchOptions& options, bool runAsSystemdService
  ) {
    launch_files::launched(std::string(appName));
    SharedWorker::instance().post(
        [args, name = appNameOrDefault(appName), workingDir = std::string(workingDir),
         token = options.activationToken, attempt = options.attempt, runAsSystemdService] {
          if (attempt && !attempt->begin(Stage::Process)) return;
          auto unconfirmed = [attempt] {
            if (attempt) attempt->stage = Stage::Unconfirmed;
          };
          const bool submitted = runAsSystemdService
              ? process::runAsyncAsSystemdService(args, name, token, workingDir, unconfirmed)
              : process::runAsync(args, token, workingDir);
          if (submitted) {
            if (attempt) attempt->accepted(Stage::Process, Stage::ProcessAccepted);
          } else {
            // May include an unknown appd outcome. Never retry a possible fork.
            unconfirmed();
            kLog.warn("could not confirm launch of '{}'", args.front());
          }
        }
    );
    return true;
  }

} // namespace

namespace desktop_entry_launch {

  std::optional<PreparedCommand> prepareCommand(std::string_view exec, bool terminal, const PrepareOptions& options) {
    const std::string decodedExec = decodeDesktopStringValue(exec);
    const std::string cleanExec = stripFieldCodes(decodedExec);
    std::vector<std::string> args;
    if (terminal) {
      auto prepared = terminal_launch::prepareCommand(
          cleanExec,
          terminal_launch::Options{
              .terminalCandidates = options.terminalCandidates,
              .useSystemTerminalDiscovery = options.useSystemTerminalDiscovery,
          }
      );
      if (!prepared.has_value()) {
        return std::nullopt;
      }
      args = std::move(*prepared);
    } else {
      args = tokenize(cleanExec);
    }

    const auto program = std::ranges::find_if_not(args, isEnvAssignment);
    if (program == args.end()) {
      return std::nullopt;
    }
    if (program->contains('/')) {
      *program = expandExecutablePath(*program);
    }
    if (program != args.begin()) {
      args.insert(args.begin(), "env");
    }
    return PreparedCommand{std::move(args)};
  }

  bool launchDefaultForMimeType(std::string_view mimeType, const std::string& activationToken) {
    const std::string mimeTypeText(mimeType);
    GAppInfo* appInfo = g_app_info_get_default_for_type(mimeTypeText.c_str(), FALSE);
    if (appInfo == nullptr) {
      kLog.warn("no default application set for MIME type '{}'", mimeType);
      return false;
    }

    GError* error = nullptr;
    const app_launch::Context context = app_launch::context(activationToken, appInfo);
    const bool launched = g_app_info_launch(appInfo, nullptr, context.get(), &error) == TRUE;
    if (!launched) {
      if (error != nullptr) {
        kLog.warn("failed to launch default application for MIME type '{}': {}", mimeType, error->message);
      } else {
        kLog.warn("failed to launch default application for MIME type '{}'", mimeType);
      }
    }
    if (error != nullptr) {
      g_error_free(error);
    }
    g_object_unref(appInfo);
    return launched;
  }

  std::optional<bool> startsOnFastGraphics(const DesktopEntry& entry) {
    if (entry.id.empty() || entry.exec.empty() || entry.terminal || !app_graphics::fastCard().has_value()) {
      return std::nullopt;
    }
    return app_graphics::startsOnFast(entry.id, entry.prefersFastGraphics);
  }

  void setStartsOnFastGraphics(const DesktopEntry& entry, bool fast) {
    if (!app_graphics::setStartsOnFast(entry.id, entry.prefersFastGraphics, fast)) {
      kLog.warn("could not save the graphics card for '{}'", entry.id);
    }
  }

  bool launchEntry(const DesktopEntry& entry, const LaunchOptions& options) {
    LaunchOptions resolved = options;
    if (resolved.dbusAppId.empty()) {
      resolved.dbusAppId = entry.id;
    }
    if (!resolved.dbusActivatable) {
      resolved.dbusActivatable = entry.dbusActivatable;
    }
    resolved.desktopActionId.clear();
    if (entry.exec.empty()) {
      return activateOrExec(resolved);
    }

    return activateOrExec(resolved, [entry, resolved] {
      const bool runAsSystemdService = effectiveRunAsSystemdService(resolved);
      const std::string command = parseCustomCommand(entry.exec, resolved.customCommand);
      auto prepared = prepareCommand(command, entry.terminal);

      if (!prepared.has_value()) {
        kLog.warn("Failed to prepare launch command for desktop entry '{}'", entry.id.empty() ? entry.name : entry.id);
        return false;
      }

      if (!entry.terminal) {
        chooseGraphics(prepared->args, entry.id, entry.prefersFastGraphics, resolved.fastGraphics);
      }
      const std::string appName = !entry.id.empty() ? entry.id : appNameOrDefault(entry.name);
      return launchPrepared(prepared->args, appName, entry.workingDir, resolved, runAsSystemdService);
    });
  }

  bool launchAction(
      const DesktopAction& action, std::string_view appName, std::string_view workingDir, bool terminal,
      const LaunchOptions& options
  ) {
    LaunchOptions resolved = options;
    if (resolved.dbusAppId.empty()) {
      resolved.dbusAppId = std::string(appName);
    }
    resolved.desktopActionId = action.id;
    if (action.exec.empty()) {
      return activateOrExec(resolved);
    }

    return activateOrExec(
        resolved, [action, appName = std::string(appName), workingDir = std::string(workingDir), terminal, resolved] {
          const bool runAsSystemdService = effectiveRunAsSystemdService(resolved);
          const std::string command = parseCustomCommand(action.exec, resolved.customCommand);
          auto prepared = prepareCommand(command, terminal);
          if (!prepared.has_value()) {
            kLog.warn(
                "Failed to prepare launch command for desktop action '{}'",
                action.id.empty() ? action.name : action.id
            );
            return false;
          }
          if (!terminal) {
            chooseGraphics(prepared->args, appName, prefersFastGraphics(appName), resolved.fastGraphics);
          }
          return launchPrepared(prepared->args, appName, workingDir, resolved, runAsSystemdService);
        }
    );
  }

} // namespace desktop_entry_launch
