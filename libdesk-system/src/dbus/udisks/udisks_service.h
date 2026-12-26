#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>

class SystemBus;

namespace sdbus {
  class IProxy;
}

// Automounts removable filesystems through org.freedesktop.UDisks2 as they appear, honouring the block device's
// HintAuto / HintIgnore / HintSystem, and ejects them on request; the drive power-off goes through
// org.andromeda.System1. Filesystems present at startup are left alone.
class UDisksService {
public:
  struct Mounted {
    std::string blockPath;
    std::string label;
    std::string mountPoint;
  };
  using MountedCallback = std::function<void(const Mounted&)>;

  explicit UDisksService(SystemBus& bus);
  ~UDisksService();

  void setMountedCallback(MountedCallback callback);
  // Off: new filesystems stay unmounted; eject still works.
  void setAutomount(bool enabled) noexcept { m_automount = enabled; }
  // Unmounts the filesystem, then powers its drive off so it is safe to unplug.
  void eject(const std::string& blockPath);

private:
  void mount(const std::string& blockPath, const std::string& label, const std::string& drivePath);
  struct Drive {
    std::string path; // the udisks2 drive object
    std::string label;
  };
  void powerOff(const Drive& drive);

  SystemBus& m_bus;
  std::unique_ptr<sdbus::IProxy> m_root;
  std::unique_ptr<sdbus::IProxy> m_system1;
  // One proxy per object, reused across calls and dropped when UDisks removes the object; a proxy must not be
  // destroyed from inside its own reply callback.
  std::map<std::string, std::unique_ptr<sdbus::IProxy>> m_calls;
  std::map<std::string, Drive> m_drives; // by block object
  MountedCallback m_mountedCallback;
  bool m_automount = true;
  std::shared_ptr<int> m_lifetimeToken = std::make_shared<int>(0);
};
