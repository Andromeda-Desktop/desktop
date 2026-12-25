#include "dbus/picture_text/picture_text_settings.h"

#include "core/log.h"
#include "protocols/bus_names.h"

#include <cstdint>
#include <sdbus-c++/sdbus-c++.h>
#include <utility>

namespace picture_text {

  namespace {
    constexpr Logger kLog("picture-text");
    constexpr auto kInterface = "org.freedesktop.portal.Settings";
  } // namespace

  SettingsFollower::SettingsFollower(sdbus::IConnection& sessionBus, std::function<void()> changed)
      : m_changed(std::move(changed)) {
    try {
      m_portal = sdbus::createProxy(
          sessionBus, sdbus::ServiceName{busname::kPortalFrontend}, sdbus::ObjectPath{"/org/freedesktop/portal/desktop"}
      );
      m_portal->uponSignal("SettingChanged")
          .onInterface(kInterface)
          .call([this](const std::string& ns, const std::string& key, const sdbus::Variant& value) {
            if (ns == kSettingsNamespace) {
              take(key, value);
            }
          });
      read(kKeepLineBreaks);
      read(kSelectInViewer);
    } catch (const sdbus::Error& error) {
      kLog.warn("settings portal: {}", error.what());
    }
  }

  // The proxy goes with its pending replies.
  SettingsFollower::~SettingsFollower() = default;

  void SettingsFollower::read(const char* key) {
    m_portal->callMethodAsync("Read")
        .onInterface(kInterface)
        .withArguments(std::string(kSettingsNamespace), std::string(key))
        .uponReplyInvoke([this, key = std::string(key)](std::optional<sdbus::Error> error, sdbus::Variant value) {
          // A shell that has not published them keeps the defaults.
          if (!error.has_value()) {
            take(key, std::move(value));
          }
        });
  }

  void SettingsFollower::take(const std::string& key, sdbus::Variant value) {
    // Read wraps the value in one more variant than SettingChanged.
    while (value.containsValueOfType<sdbus::Variant>()) {
      value = value.get<sdbus::Variant>();
    }
    if (!value.containsValueOfType<std::uint32_t>()) {
      return;
    }
    const bool on = value.get<std::uint32_t>() == 1;
    Settings next = m_values;
    if (key == kKeepLineBreaks) {
      next.keepLineBreaks = on;
    } else if (key == kSelectInViewer) {
      next.selectInViewer = on;
    }
    if (next != m_values) {
      m_values = next;
      if (m_changed) {
        m_changed();
      }
    }
  }

} // namespace picture_text
