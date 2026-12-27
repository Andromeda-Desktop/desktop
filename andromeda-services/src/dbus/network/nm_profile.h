#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sdbus-c++/Types.h>
#include <string>
#include <string_view>
#include <vector>

class SystemBus;

// Reads of NetworkManager connection profiles shared by the hotspot and the Wi-Fi service. Every call is async;
// callbacks hold their own proxies, so a reply still arrives after the caller dropped its objects: the caller guards
// its own lifetime.
namespace nm_profile {

  using Settings = std::map<std::string, std::map<std::string, sdbus::Variant>>;
  // An error message, or the found object path (empty when none matched).
  using Found = std::function<void(std::optional<std::string> error, std::string path)>;

  // The 802-11-wireless ssid of a profile's settings.
  [[nodiscard]] std::optional<std::string> ssidOf(const Settings& settings);
  // A string setting value; nullopt when the setting or key is missing or not a string.
  [[nodiscard]] std::optional<std::string> stringOf(const Settings& settings, const std::string& setting,
                                                    const std::string& key);
  // An 802-11-wireless profile in access-point mode (a hotspot).
  [[nodiscard]] bool isAccessPoint(const Settings& settings);
  // An 802-11-wireless profile for a network that does not broadcast its name.
  [[nodiscard]] bool isHidden(const Settings& settings);

  // One async check per object; reports the first object in list order that matched.
  struct FirstMatch {
    std::vector<sdbus::ObjectPath> paths;
    std::vector<bool> matched;
    std::size_t pending = 0;
    Found done;

    static std::shared_ptr<FirstMatch> start(std::vector<sdbus::ObjectPath> paths, Found done);
    void settle(std::size_t index, bool match);
  };

  // The first saved profile, in NetworkManager's list order, whose settings satisfy `match`.
  void findProfile(SystemBus& bus, std::function<bool(const Settings&)> match, Found done);

  // The settings of the profile at `path` with the secrets of `secretSetting` merged in. Without the stored secrets
  // (NetworkManager refuses, or an agent owns them) the plain settings arrive: the error is only for settings that
  // cannot be read.
  void readWithSecrets(SystemBus& bus, const std::string& path, const std::string& secretSetting,
                       std::function<void(std::optional<std::string> error, Settings settings)> done);

} // namespace nm_profile
