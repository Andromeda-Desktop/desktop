#pragma once

#include <functional>
#include <memory>
#include <string>

namespace sdbus {
  class IConnection;
  class IProxy;
  class Variant;
} // namespace sdbus

namespace picture_text {

  // The user's choices for text in pictures. The shell keeps them and its Settings portal publishes them as
  // uint32, 1 = on; both are on until it says otherwise.
  struct Settings {
    bool keepLineBreaks = true;
    bool selectInViewer = true;
    bool operator==(const Settings&) const = default;
  };
  inline constexpr auto kSettingsNamespace = "org.andromeda.picture-text";
  inline constexpr auto kKeepLineBreaks = "keep-line-breaks";
  inline constexpr auto kSelectInViewer = "select-in-viewer";

  // Follows them for an app process. `changed` runs after values() changed.
  class SettingsFollower {
  public:
    SettingsFollower(sdbus::IConnection& sessionBus, std::function<void()> changed);
    ~SettingsFollower();
    SettingsFollower(const SettingsFollower&) = delete;
    SettingsFollower& operator=(const SettingsFollower&) = delete;

    [[nodiscard]] const Settings& values() const noexcept { return m_values; }

  private:
    void read(const char* key);
    void take(const std::string& key, sdbus::Variant value);

    Settings m_values;
    std::function<void()> m_changed;
    std::unique_ptr<sdbus::IProxy> m_portal;
  };

} // namespace picture_text
