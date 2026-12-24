#pragma once

#include <functional>
#include <string>
#include <vector>

class BluetoothService;
class Flex;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  struct SettingsBluetoothContext {
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    float scale = 1.0F;
    BluetoothService* bluetooth = nullptr;
    // "bt:<alias>" with the device path after a tab while a device's detail page is open, else empty.
    std::string detail;
    std::function<void(std::string)> openDetail;
    std::function<void()> back;
  };

  // The Bluetooth page: what is connected with its charge, the devices it knows, those nearby, two settings; or one
  // device's details.
  void addSettingsBluetooth(Flex& content, const SettingsBluetoothContext& ctx);

} // namespace settings
