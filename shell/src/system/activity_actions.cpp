#include "system/activity_actions.h"

#include "core/shared_worker.h"
#include "dbus/system_interactive_call.h"
#include "protocols/async_file_writer.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include "dbus/system_bus.h"

#include <systemd/sd-bus.h>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <sstream>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

  const sdbus::ServiceName kBusName{"org.freedesktop.systemd1"};
  const sdbus::ObjectPath kManagerPath{"/org/freedesktop/systemd1"};
  constexpr auto kManager = "org.freedesktop.systemd1.Manager";
  constexpr auto kOverrideMarker = "X-Andromeda-Override=true";

  bool deniedText(std::string_view error) {
    return error.contains("AccessDenied") || error.contains("InteractiveAuthorizationRequired") || error.contains("NotAuthorized")
           || error.contains("Dismissed");
  }

  ActivityActionResult fromError(std::string error) {
    ActivityActionResult result;
    result.accessDenied = deniedText(error);
    result.error = std::move(error);
    return result;
  }

  bool isAutostartUnit(const SystemdUnit& unit) { return unit.name.ends_with("@autostart.service"); }

  const AutostartEntry* autostartFor(const SystemdUnit& unit, const std::vector<AutostartEntry>& autostart) {
    const auto it = std::ranges::find(autostart, unit.name, &AutostartEntry::unitName);
    return it == autostart.end() ? nullptr : &*it;
  }

  std::string readAll(const fs::path& path) {
    std::ifstream in(path);
    std::stringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
  }

  // Removes every "Hidden=" line of the [Desktop Entry] group, then inserts one when hidden.
  std::string withHidden(const std::string& text, bool hidden) {
    std::istringstream in(text);
    std::string out;
    std::string line;
    bool inGroup = false;
    while (std::getline(in, line)) {
      if (!line.empty() && line.front() == '[') {
        inGroup = line == "[Desktop Entry]";
        out += line + "\n";
        if (inGroup && hidden) {
          out += "Hidden=true\n";
        }
        continue;
      }
      if (inGroup && line.starts_with("Hidden=")) {
        continue;
      }
      out += line + "\n";
    }
    return out;
  }

  void callSystemInteractive(
      SystemBus* bus, const char* method, const dbus::InteractiveArgs& args, ActivityActions::Reply reply
  ) {
    if (bus == nullptr) {
      reply(fromError("no system bus"));
      return;
    }
    dbus::callInteractive(
        *bus,
        "org.freedesktop.systemd1", "/org/freedesktop/systemd1", kManager, method, args,
        [reply = std::move(reply)](sd_bus_message* result, std::string error) {
          if (result == nullptr) {
            reply(fromError(std::move(error)));
            return;
          }
          reply(ActivityActionResult{.ok = true});
        }
    );
  }

  dbus::InteractiveArgs unitFilesArgs(const std::string& name, bool withForce) {
    return [name, withForce](sd_bus_message* m) {
      return withForce ? sd_bus_message_append(m, "asbb", 1, name.c_str(), 0, 0)
                       : sd_bus_message_append(m, "asb", 1, name.c_str(), 0);
    };
  }

} // namespace

bool setAutostartHidden(const std::string& userDir, const AutostartEntry& entry, bool hidden, std::string& error) {
  const fs::path target = fs::path(userDir) / (entry.id + ".desktop");
  std::error_code ec;
  const std::string current = readAll(target);
  const bool ours = current.contains(kOverrideMarker);
  if (!hidden) {
    if (ours) {
      fs::remove(target, ec);
    } else if (!current.empty()) {
      if (!andromeda::writeFileReplacing(target, withHidden(current, false), {.synced = true})) {
        error = "Can't write " + target.string();
        return false;
      }
    }
    return true;
  }
  fs::create_directories(userDir, ec);
  std::string text;
  if (!current.empty()) {
    text = withHidden(current, true); // the user's own entry keeps everything but gains Hidden=true
  } else {
    text = "[Desktop Entry]\nType=Application\nName=" + entry.name + "\nHidden=true\n" + kOverrideMarker + "\n";
  }
  if (!andromeda::writeFileReplacing(target, text, {.synced = true})) {
    error = "Can't write " + target.string();
    return false;
  }
  return true;
}

ActivityActions::ActivityActions(sdbus::IConnection& userBus, SystemBus* systemBus)
    : m_userBus(userBus), m_interactiveBus(systemBus),
      m_systemBus(systemBus != nullptr ? &systemBus->connection() : nullptr) {}

ActivityActions::~ActivityActions() = default;

sdbus::IProxy& ActivityActions::proxyFor(const SystemdUnit& unit, const std::string& path) {
  const std::string key = (unit.systemManager ? "s:" : "u:") + path;
  auto& proxy = m_proxies[key];
  if (proxy == nullptr) {
    proxy = sdbus::createProxy(unit.systemManager ? *m_systemBus : m_userBus, kBusName, sdbus::ObjectPath{path});
  }
  return *proxy;
}

void ActivityActions::stop(const SystemdUnit& unit, Reply reply) {
  if (unit.systemManager) {
    callSystemInteractive(
        m_interactiveBus, "StopUnit",
        [&unit](sd_bus_message* m) { return sd_bus_message_append(m, "ss", unit.name.c_str(), "replace"); }, std::move(reply));
    return;
  }
  try {
    proxyFor(unit, kManagerPath).callMethodAsync("StopUnit").onInterface(kManager).withArguments(unit.name, std::string("replace")).uponReplyInvoke(
        [reply = std::move(reply)](std::optional<sdbus::Error> error, const sdbus::ObjectPath& /*job*/) {
          reply(error.has_value() ? fromError(error->getName() + ": " + error->getMessage()) : ActivityActionResult{.ok = true});
        }
    );
  } catch (const sdbus::Error& e) {
    reply(fromError(e.what()));
  }
}

void ActivityActions::forceQuit(const SystemdUnit& unit, Reply reply) {
  constexpr std::int32_t kSigKill = 9;
  if (unit.systemManager) {
    callSystemInteractive(
        m_interactiveBus, "KillUnit",
        [&unit](sd_bus_message* m) { return sd_bus_message_append(m, "ssi", unit.name.c_str(), "all", kSigKill); },
        std::move(reply));
    return;
  }
  try {
    proxyFor(unit, kManagerPath)
        .callMethodAsync("KillUnit")
        .onInterface(kManager)
        .withArguments(unit.name, std::string("all"), kSigKill)
        .uponReplyInvoke([reply = std::move(reply)](std::optional<sdbus::Error> error) {
          reply(error.has_value() ? fromError(error->getName() + ": " + error->getMessage()) : ActivityActionResult{.ok = true});
        });
  } catch (const sdbus::Error& e) {
    reply(fromError(e.what()));
  }
}

void ActivityActions::setFrozen(const SystemdUnit& unit, bool frozen, Reply reply) {
  const char* method = frozen ? "FreezeUnit" : "ThawUnit";
  if (unit.systemManager) {
    callSystemInteractive(
        m_interactiveBus, method, [&unit](sd_bus_message* m) { return sd_bus_message_append(m, "s", unit.name.c_str()); },
        std::move(reply));
    return;
  }
  try {
    proxyFor(unit, kManagerPath)
        .callMethodAsync(method)
        .onInterface(kManager)
        .withArguments(unit.name)
        .uponReplyInvoke([reply = std::move(reply)](std::optional<sdbus::Error> error) {
          reply(error.has_value() ? fromError(error->getName() + ": " + error->getMessage()) : ActivityActionResult{.ok = true});
        });
  } catch (const sdbus::Error& e) {
    reply(fromError(e.what()));
  }
}

ActivityActions::Limits ActivityActions::limits(const std::string& unit, const Limits& actual) const {
  const auto it = m_limits.find(unit);
  return it != m_limits.end() ? it->second.value(actual) : actual;
}

void ActivityActions::observeLimits(const std::string& unit, const Limits& actual) {
  if (const auto it = m_limits.find(unit); it != m_limits.end()) {
    it->second.observe(actual);
  }
}

void ActivityActions::setLimits(const SystemdUnit& unit, const Limits& wanted, Reply reply) {
  const auto ticket = m_limits.try_emplace(unit.name).first->second.request(wanted);
  sendLimits(
      unit, wanted,
      [this, alive = std::weak_ptr<int>(m_alive), name = unit.name, ticket,
       reply = std::move(reply)](ActivityActionResult result) {
        if (!alive.expired()) {
          auto& limits = m_limits.at(name);
          if (result.ok) {
            limits.accepted(ticket);
          } else {
            limits.end(ticket);
          }
        }
        reply(std::move(result));
      }
  );
}

void ActivityActions::sendLimits(const SystemdUnit& unit, const Limits& wanted, Reply reply) {
  const std::uint64_t cpuQuotaPerSecUsec = wanted.cpuQuotaPerSecUsec;
  const std::uint64_t memoryHighBytes = wanted.memoryHighBytes;
  if (unit.systemManager) {
    callSystemInteractive(
        m_interactiveBus, "SetUnitProperties",
        [&](sd_bus_message* m) {
          return sd_bus_message_append(
              m, "sba(sv)", unit.name.c_str(), 1, 2, "CPUQuotaPerSecUSec", "t", cpuQuotaPerSecUsec, "MemoryHigh", "t",
              memoryHighBytes
          );
        },
        std::move(reply)
    );
    return;
  }
  const std::vector<sdbus::Struct<std::string, sdbus::Variant>> props{
      {std::string("CPUQuotaPerSecUSec"), sdbus::Variant(cpuQuotaPerSecUsec)},
      {std::string("MemoryHigh"), sdbus::Variant(memoryHighBytes)},
  };
  try {
    proxyFor(unit, kManagerPath)
        .callMethodAsync("SetUnitProperties")
        .onInterface(kManager)
        .withArguments(unit.name, true, props)
        .uponReplyInvoke([reply = std::move(reply)](std::optional<sdbus::Error> error) {
          reply(error.has_value() ? fromError(error->getName() + ": " + error->getMessage()) : ActivityActionResult{.ok = true});
        });
  } catch (const sdbus::Error& e) {
    reply(fromError(e.what()));
  }
}

void ActivityActions::describeUnit(
    const std::string& name, bool systemManager, std::function<void(std::optional<SystemdUnit>)> reply
) {
  SystemdUnit unit{.name = name, .systemManager = systemManager};
  if (systemManager && m_systemBus == nullptr) {
    reply(std::nullopt);
    return;
  }
  using Properties = std::map<sdbus::PropertyName, sdbus::Variant>;
  const auto text = [](const Properties& props, const char* key) {
    const auto it = props.find(sdbus::PropertyName{key});
    return it != props.end() ? it->second.get<std::string>() : std::string();
  };
  try {
    proxyFor(unit, kManagerPath).callMethodAsync("GetUnit").onInterface(kManager).withArguments(name).uponReplyInvoke(
        [this, unit, reply, text](std::optional<sdbus::Error> error, const sdbus::ObjectPath& path) {
          if (error.has_value()) {
            reply(std::nullopt);
            return;
          }
          SystemdUnit found = unit;
          found.objectPath = path;
          auto& proxy = proxyFor(found, path);
          proxy.getAllPropertiesAsync().onInterface("org.freedesktop.systemd1.Unit").uponReplyInvoke(
              [found, reply, text, &proxy](std::optional<sdbus::Error> unitError, const Properties& props) {
                if (unitError.has_value()) {
                  reply(std::nullopt);
                  return;
                }
                SystemdUnit unit = found;
                unit.activeState = text(props, "ActiveState");
                unit.subState = text(props, "SubState");
                unit.unitFileState = text(props, "UnitFileState");
                unit.fragmentPath = text(props, "FragmentPath");
                const char* typed = unit.name.ends_with(".socket") ? "org.freedesktop.systemd1.Socket"
                                                                   : "org.freedesktop.systemd1.Service";
                proxy.getAllPropertiesAsync().onInterface(typed).uponReplyInvoke(
                    [unit, reply, text](std::optional<sdbus::Error> typedError, const Properties& typedProps) {
                      SystemdUnit described = unit;
                      if (!typedError.has_value()) {
                        described.controlGroup = text(typedProps, "ControlGroup");
                      }
                      reply(std::move(described));
                    }
                );
              }
          );
        }
    );
  } catch (const sdbus::Error&) {
    reply(std::nullopt);
  }
}

void ActivityActions::setAutostartHiddenAsync(
    const SystemdUnit& unit, const std::vector<AutostartEntry>& autostart, const std::string& autostartUserDir,
    bool hidden, Reply reply
) {
  const AutostartEntry* entry = autostartFor(unit, autostart);
  if (entry == nullptr) {
    reply(ActivityActionResult{.error = "No autostart file for " + unit.name});
    return;
  }
  // SharedWorker's one thread keeps toggles of one file in order.
  SharedWorker::instance().post<ActivityActionResult>(
      m_alive,
      [userDir = autostartUserDir, entry = *entry, hidden] {
        ActivityActionResult result;
        result.ok = setAutostartHidden(userDir, entry, hidden, result.error);
        return result;
      },
      std::move(reply)
  );
}

void ActivityActions::disableAtLogin(
    const SystemdUnit& unit, const std::vector<AutostartEntry>& autostart, const std::string& autostartUserDir, Reply reply
) {
  if (isAutostartUnit(unit)) {
    setAutostartHiddenAsync(unit, autostart, autostartUserDir, true, std::move(reply));
    return;
  }
  if (unit.systemManager) {
    callSystemInteractive(m_interactiveBus, "DisableUnitFiles", unitFilesArgs(unit.name, false), [this, unit, reply](ActivityActionResult result) {
      if (result.ok) {
        checkOnDemand(unit, std::move(result), reply);
      } else {
        reply(std::move(result));
      }
    });
    return;
  }
  using Change = sdbus::Struct<std::string, std::string, std::string>;
  try {
    auto& manager = proxyFor(unit, kManagerPath);
    manager.callMethodAsync("DisableUnitFiles").onInterface(kManager).withArguments(std::vector<std::string>{unit.name}, false).uponReplyInvoke(
        [this, unit, reply, &manager](std::optional<sdbus::Error> error, const std::vector<Change>& /*changes*/) {
          if (error.has_value()) {
            reply(fromError(error->getName() + ": " + error->getMessage()));
            return;
          }
          // Reload so UnitFileState shows "disabled" at once; a user manager reload needs no authorization.
          manager.callMethodAsync("Reload").onInterface(kManager).uponReplyInvoke([this, unit, reply](std::optional<sdbus::Error>) {
            checkOnDemand(unit, ActivityActionResult{.ok = true}, reply);
          });
        }
    );
  } catch (const sdbus::Error& e) {
    reply(fromError(e.what()));
  }
}

void ActivityActions::enableAtLogin(
    const SystemdUnit& unit, const std::vector<AutostartEntry>& autostart, const std::string& autostartUserDir, Reply reply
) {
  if (isAutostartUnit(unit)) {
    setAutostartHiddenAsync(unit, autostart, autostartUserDir, false, std::move(reply));
    return;
  }
  if (unit.systemManager) {
    callSystemInteractive(m_interactiveBus, "EnableUnitFiles", unitFilesArgs(unit.name, true), std::move(reply));
    return;
  }
  using Change = sdbus::Struct<std::string, std::string, std::string>;
  try {
    auto& manager = proxyFor(unit, kManagerPath);
    manager.callMethodAsync("EnableUnitFiles").onInterface(kManager).withArguments(std::vector<std::string>{unit.name}, false, false).uponReplyInvoke(
        [reply, &manager](std::optional<sdbus::Error> error, bool /*carriesInstallInfo*/, const std::vector<Change>& /*changes*/) {
          if (error.has_value()) {
            reply(fromError(error->getName() + ": " + error->getMessage()));
            return;
          }
          manager.callMethodAsync("Reload").onInterface(kManager).uponReplyInvoke([reply](std::optional<sdbus::Error>) {
            reply(ActivityActionResult{.ok = true});
          });
        }
    );
  } catch (const sdbus::Error& e) {
    reply(fromError(e.what()));
  }
}

// A unit with TriggeredBy= (a socket, path or timer) or a D-Bus name can start again without its [Install] links.
void ActivityActions::checkOnDemand(const SystemdUnit& unit, ActivityActionResult result, Reply reply) {
  if ((unit.systemManager && m_systemBus == nullptr) || unit.objectPath.empty()) {
    reply(std::move(result));
    return;
  }
  using Properties = std::map<sdbus::PropertyName, sdbus::Variant>;
  auto& proxy = proxyFor(unit, unit.objectPath);
  proxy.getAllPropertiesAsync().onInterface("org.freedesktop.systemd1.Unit").uponReplyInvoke(
      [unit, result, reply, &proxy](std::optional<sdbus::Error> error, const Properties& props) {
        ActivityActionResult checked = result;
        if (!error.has_value()) {
          if (const auto it = props.find(sdbus::PropertyName{"TriggeredBy"}); it != props.end()) {
            checked.stillStartsOnDemand = !it->second.get<std::vector<std::string>>().empty();
          }
        }
        if (checked.stillStartsOnDemand || !unit.name.ends_with(".service")) {
          reply(std::move(checked));
          return;
        }
        proxy.getAllPropertiesAsync().onInterface("org.freedesktop.systemd1.Service").uponReplyInvoke(
            [checked, reply](std::optional<sdbus::Error> serviceError, const Properties& serviceProps) {
              ActivityActionResult final = checked;
              if (!serviceError.has_value()) {
                if (const auto it = serviceProps.find(sdbus::PropertyName{"BusName"}); it != serviceProps.end()) {
                  final.stillStartsOnDemand = !it->second.get<std::string>().empty();
                }
              }
              reply(std::move(final));
            }
        );
      }
  );
}
