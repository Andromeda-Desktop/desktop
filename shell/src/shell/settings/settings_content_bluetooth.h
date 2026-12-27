#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class BluetoothAgent;
class BluetoothService;
class Flex;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  // What the page holds open; the window clears it on leaving.
  struct BluetoothPageState {
    std::string open;   // device path with its details showing
    std::string forget; // device path asked "Forget?"
    bool options = false;
    std::string code; // typed PIN or passkey
    std::uint64_t codeFor = 0;
    std::string findableError;
    std::shared_ptr<int> alive = std::make_shared<int>(0);

    void reset();
  };

  struct SettingsBluetoothContext {
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    float scale = 1.0F;
    BluetoothService* bluetooth = nullptr;
    BluetoothAgent* agent = nullptr;
    BluetoothPageState* page = nullptr;
    // A search result's row, which may stand under "Options".
    std::string highlight;
    std::function<void()> rebuild;
    std::function<void()> openSound;
    std::function<void()> openBattery;
    // The percent below which this device's battery warns, 0 for never; empty when nothing can warn for it.
    std::function<std::optional<int>(const std::string& address)> batteryWarning;
  };

  // The Bluetooth page: the devices it knows, those nearby and their pairing, and the options.
  void addSettingsBluetooth(Flex& content, const SettingsBluetoothContext& ctx);

} // namespace settings
