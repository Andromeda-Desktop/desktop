#include "dbus/udisks/udisks_service.h"
#include "protocols/bus_names.h"

#include "core/log.h"
#include "dbus/service_notice.h"
#include "dbus/system_bus.h"
#include "i18n/i18n.h"

#include <sdbus-c++/sdbus-c++.h>
#include <string_view>
#include <vector>

namespace {

  constexpr Logger kLog("drives");

  // A drive writes out what is still in memory before it answers, and a slow stick takes minutes.
  constexpr auto kWriteOutTimeout = std::chrono::minutes(10);

  void ejectFailed(bool unmounted, const sdbus::Error& error) {
    kLog.warn("eject failed: {}", error.what());
    service_notice::actionFailed(i18n::tr("notifications.internal.drive"),
                                 i18n::tr(unmounted ? "notifications.internal.drive-power-off-failed"
                                                   : "notifications.internal.drive-unmount-failed"),
                                 NoticeTarget::Nothing{}, error.getName());
  }

  void ejected(const std::string& label) {
    kLog.info("ejected {}", Private{label});
    service_notice::info(i18n::tr("notifications.internal.drive"),
                         i18n::tr("notifications.internal.drive-ejected", "label", label), {},
                         NoticeTarget::Nothing{});
  }


  const sdbus::ServiceName kBusName{"org.freedesktop.UDisks2"};
  const sdbus::ObjectPath kRootPath{"/org/freedesktop/UDisks2"};
  constexpr auto kObjectManager = "org.freedesktop.DBus.ObjectManager";
  constexpr auto kBlock = "org.freedesktop.UDisks2.Block";
  constexpr auto kFilesystem = "org.freedesktop.UDisks2.Filesystem";
  // PowerOff goes through System1, which checks udisks2's polkit action on this user; Mount stays direct
  // because udisks2 picks the mount directory and file owner from its caller.
  const sdbus::ServiceName kSystem1BusName{busname::kSystem1};
  const sdbus::ObjectPath kSystem1StoragePath{"/org/andromeda/System1/Storage"};
  constexpr auto kSystem1DrivesInterface = "org.andromeda.System1.Drives";

  using Properties = std::map<std::string, sdbus::Variant>;
  using ObjectInterfaces = std::map<std::string, Properties>;

  template <typename T> T propertyOr(const Properties& properties, std::string_view name, T fallback) {
    const auto it = properties.find(std::string(name));
    if (it == properties.end()) {
      return fallback;
    }
    try {
      return it->second.get<T>();
    } catch (const sdbus::Error&) {
      return fallback;
    }
  }

  std::string label(const Properties& block) {
    std::string name = propertyOr<std::string>(block, "IdLabel", {});
    return name.empty() ? propertyOr<std::string>(block, "IdType", "drive") : name;
  }

} // namespace

UDisksService::UDisksService(SystemBus& bus) : m_bus(bus) {
  m_root = sdbus::createProxy(m_bus.connection(), kBusName, kRootPath);
  m_system1 = sdbus::createProxy(m_bus.connection(), kSystem1BusName, kSystem1StoragePath);
  m_root->uponSignal("InterfacesAdded")
      .onInterface(kObjectManager)
      .call([this](const sdbus::ObjectPath& path, const ObjectInterfaces& interfaces) {
        const auto block = interfaces.find(kBlock);
        const auto filesystem = interfaces.find(kFilesystem);
        if (block == interfaces.end() || filesystem == interfaces.end()) {
          return;
        }
        const Properties& props = block->second;
        const bool automount = propertyOr<bool>(props, "HintAuto", false)
            && !propertyOr<bool>(props, "HintIgnore", false)
            && !propertyOr<bool>(props, "HintSystem", true);
        const auto mountPoints =
            propertyOr<std::vector<std::vector<std::uint8_t>>>(filesystem->second, "MountPoints", {});
        if (m_automount && automount && mountPoints.empty()) {
          mount(path, label(props), propertyOr<sdbus::ObjectPath>(props, "Drive", sdbus::ObjectPath{"/"}));
        }
      });
  m_root->uponSignal("InterfacesRemoved")
      .onInterface(kObjectManager)
      .call([this](const sdbus::ObjectPath& path, const std::vector<std::string>& /*interfaces*/) {
        m_drives.erase(path);
        m_calls.erase(path);
      });
}

UDisksService::~UDisksService() = default;

void UDisksService::setMountedCallback(MountedCallback callback) { m_mountedCallback = std::move(callback); }

void UDisksService::mount(const std::string& blockPath, const std::string& name, const std::string& drivePath) {
  m_drives[blockPath] = {.path = drivePath, .label = name};
  auto& proxy = m_calls[blockPath];
  if (proxy == nullptr) {
    proxy = sdbus::createProxy(m_bus.connection(), kBusName, sdbus::ObjectPath{blockPath});
  }
  const std::weak_ptr<int> alive = m_lifetimeToken;
  proxy->callMethodAsync("Mount")
      .onInterface(kFilesystem)
      .withArguments(Properties{})
      .uponReplyInvoke([this, alive, blockPath, name](std::optional<sdbus::Error> err, std::string mountPoint) {
        if (alive.expired()) {
          return;
        }
        if (err.has_value()) {
          kLog.warn("mount {} failed: {}", blockPath, err->what());
          // Files got there first, or the drive is out again.
          if (err->getName() != "org.freedesktop.UDisks2.Error.AlreadyMounted" && m_drives.contains(blockPath)) {
            service_notice::actionFailed(
                i18n::tr("notifications.internal.drive"),
                i18n::tr("notifications.internal.drive-mount-failed", "label", name), NoticeTarget::Nothing{},
                err->getName()
            );
          }
          return;
        }
        kLog.info("mounted {} at {}", Private{name}, mountPoint);
        if (m_mountedCallback) {
          m_mountedCallback({.blockPath = blockPath, .label = name, .mountPoint = mountPoint});
        }
      });
}

void UDisksService::eject(const std::string& blockPath) {
  const auto it = m_drives.find(blockPath);
  const Drive drive = it != m_drives.end() ? it->second : Drive{};
  try {
    auto& proxy = m_calls[blockPath];
    if (proxy == nullptr) {
      proxy = sdbus::createProxy(m_bus.connection(), kBusName, sdbus::ObjectPath{blockPath});
    }
    const std::weak_ptr<int> alive = m_lifetimeToken;
    proxy->callMethodAsync("Unmount")
        .onInterface(kFilesystem)
        .withTimeout(kWriteOutTimeout)
        .withArguments(Properties{})
        .uponReplyInvoke([this, alive, drive](std::optional<sdbus::Error> err) {
          if (alive.expired()) {
            return;
          }
          if (err) {
            ejectFailed(false, *err);
          } else if (!drive.path.empty() && drive.path != "/") {
            powerOff(drive);
          } else {
            ejected(drive.label);
          }
        });
  } catch (const sdbus::Error& e) {
    ejectFailed(false, e);
  }
}

void UDisksService::powerOff(const Drive& drive) {
  const std::weak_ptr<int> alive = m_lifetimeToken;
  try {
    m_system1->callMethodAsync("PowerOff")
        .onInterface(kSystem1DrivesInterface)
        .withTimeout(kWriteOutTimeout)
        .withArguments(sdbus::ObjectPath{drive.path}, Properties{})
        .uponReplyInvoke([alive, label = drive.label](std::optional<sdbus::Error> err) {
          if (alive.expired()) {
            return;
          }
          if (err) {
            ejectFailed(true, *err);
          } else {
            ejected(label);
          }
        });
  } catch (const sdbus::Error& e) {
    ejectFailed(true, e);
  }
}
