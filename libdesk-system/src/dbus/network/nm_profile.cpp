#include "dbus/network/nm_profile.h"

#include "core/log.h"
#include "dbus/system_bus.h"

#include <sdbus-c++/sdbus-c++.h>
#include <utility>

namespace nm_profile {

  namespace {

    constexpr Logger kLog("network");

    const sdbus::ServiceName kNmBusName{"org.freedesktop.NetworkManager"};
    const sdbus::ObjectPath kSettingsPath{"/org/freedesktop/NetworkManager/Settings"};
    constexpr auto kSettingsInterface = "org.freedesktop.NetworkManager.Settings";
    constexpr auto kConnectionInterface = "org.freedesktop.NetworkManager.Settings.Connection";

    using Proxy = std::shared_ptr<sdbus::IProxy>;

    Proxy proxy(SystemBus& bus, const std::string& path) {
      return Proxy(sdbus::createProxy(bus.connection(), kNmBusName, sdbus::ObjectPath{path}));
    }

  } // namespace

  std::optional<std::string> ssidOf(const Settings& settings) {
    const auto wireless = settings.find("802-11-wireless");
    if (wireless == settings.end()) {
      return std::nullopt;
    }
    const auto ssid = wireless->second.find("ssid");
    if (ssid == wireless->second.end()) {
      return std::nullopt;
    }
    try {
      const auto bytes = ssid->second.get<std::vector<std::uint8_t>>();
      return std::string(bytes.begin(), bytes.end());
    } catch (const sdbus::Error&) {
      return std::nullopt;
    }
  }

  std::optional<std::string> stringOf(const Settings& settings, const std::string& setting, const std::string& key) {
    const auto group = settings.find(setting);
    if (group == settings.end()) {
      return std::nullopt;
    }
    const auto value = group->second.find(key);
    if (value == group->second.end()) {
      return std::nullopt;
    }
    try {
      return value->second.get<std::string>();
    } catch (const sdbus::Error&) {
      return std::nullopt;
    }
  }

  bool isAccessPoint(const Settings& settings) {
    const auto mode = stringOf(settings, "802-11-wireless", "mode");
    return mode.has_value() && *mode == "ap";
  }

  bool isHidden(const Settings& settings) {
    const auto group = settings.find("802-11-wireless");
    if (group == settings.end()) {
      return false;
    }
    const auto value = group->second.find("hidden");
    if (value == group->second.end()) {
      return false;
    }
    try {
      return value->second.get<bool>();
    } catch (const sdbus::Error&) {
      return false;
    }
  }

  std::shared_ptr<FirstMatch> FirstMatch::start(std::vector<sdbus::ObjectPath> paths, Found done) {
    auto match = std::make_shared<FirstMatch>();
    match->matched.assign(paths.size(), false);
    match->pending = paths.size();
    match->paths = std::move(paths);
    match->done = std::move(done);
    if (match->pending == 0) {
      match->done(std::nullopt, {});
    }
    return match;
  }

  void FirstMatch::settle(std::size_t index, bool match) {
    matched[index] = match;
    if (--pending != 0) {
      return;
    }
    for (std::size_t i = 0; i < paths.size(); ++i) {
      if (matched[i]) {
        done(std::nullopt, paths[i]);
        return;
      }
    }
    done(std::nullopt, {});
  }

  void findProfile(SystemBus& bus, std::function<bool(const Settings&)> match, Found done) {
    const auto matches = [&bus](const std::string& path, std::function<bool(const Settings&)> predicate,
                                std::function<void(bool)> result) {
      try {
        auto connection = proxy(bus, path);
        connection->callMethodAsync("GetSettings")
            .onInterface(kConnectionInterface)
            .uponReplyInvoke([connection, predicate = std::move(predicate), result = std::move(result)](
                                 std::optional<sdbus::Error> error, const Settings& settings) {
              result(!error.has_value() && predicate(settings));
            });
      } catch (const sdbus::Error&) {
        result(false);
      }
    };
    try {
      auto settings = proxy(bus, kSettingsPath);
      settings->callMethodAsync("ListConnections")
          .onInterface(kSettingsInterface)
          .uponReplyInvoke([settings, matches, match = std::move(match), done](std::optional<sdbus::Error> error,
                                                                              std::vector<sdbus::ObjectPath> paths) {
            if (error.has_value()) {
              done(error->what(), {});
              return;
            }
            auto first = FirstMatch::start(std::move(paths), done);
            for (std::size_t i = 0; i < first->paths.size(); ++i) {
              matches(first->paths[i], match, [first, i](bool matched) { first->settle(i, matched); });
            }
          });
    } catch (const sdbus::Error& e) {
      done(e.what(), {});
    }
  }

  void readWithSecrets(SystemBus& bus, const std::string& path, const std::string& secretSetting,
                       std::function<void(std::optional<std::string> error, Settings settings)> done) {
    try {
      auto connection = proxy(bus, path);
      connection->callMethodAsync("GetSettings")
          .onInterface(kConnectionInterface)
          .uponReplyInvoke([connection, secretSetting, done](std::optional<sdbus::Error> reply, Settings settings) {
            if (reply.has_value()) {
              done(reply->what(), {});
              return;
            }
            try {
              connection->callMethodAsync("GetSecrets")
                  .onInterface(kConnectionInterface)
                  .withArguments(secretSetting)
                  .uponReplyInvoke([connection, settings, done](std::optional<sdbus::Error> secretsError,
                                                                const Settings& secrets) {
                    if (secretsError.has_value()) {
                      kLog.debug("profile secrets unavailable: {}", PrivateQuotes{secretsError->what()});
                    }
                    Settings merged = settings;
                    for (const auto& [setting, values] : secrets) {
                      for (const auto& [key, value] : values) {
                        merged[setting][key] = value;
                      }
                    }
                    done(std::nullopt, std::move(merged));
                  });
            } catch (const sdbus::Error& e) {
              kLog.debug("profile secrets request failed: {}", PrivateQuotes{e.what()});
              done(std::nullopt, settings);
            }
          });
    } catch (const sdbus::Error& e) {
      done(e.what(), {});
    }
  }

} // namespace nm_profile
