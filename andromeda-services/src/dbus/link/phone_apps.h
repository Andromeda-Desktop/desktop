#pragma once

#include "dbus/link/link_phone_state.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class SessionBus;

namespace sdbus {
  class IProxy;
} // namespace sdbus

namespace android {

  struct PhoneApp {
    std::string package;
    std::string name;
    std::string version;
    std::uint64_t versionCode = 0;
    std::uint64_t bytes = 0;
    std::vector<std::string> chips; // its native code is made for these; empty: it has none

    bool operator==(const PhoneApp&) const = default;
  };

  // By name. An app with a package name no Android app can have is left out: the name becomes a path here.
  [[nodiscard]] std::optional<std::vector<PhoneApp>> parsePhoneApps(std::string_view json);
  [[nodiscard]] bool validPackage(std::string_view name);
  // A file of an app as Android names them ("base.apk"): safe to write under a folder of ours.
  [[nodiscard]] bool validApkName(std::string_view name);
  // Whether the phone's copy runs here: without native code, or with some for this computer's processor. A copy made
  // only for a phone's needs the part "phone-only".
  [[nodiscard]] bool runsHere(const PhoneApp& app, bool phoneOnlyPart);
  // The app someone looks for by name: the one called that, else the first whose name starts with it. Case and spaces
  // do not count; nullptr for fewer than three letters.
  [[nodiscard]] const PhoneApp* named(const std::vector<PhoneApp>& apps, std::string_view wanted);
  // `name` as named() compares it.
  [[nodiscard]] std::string plainName(std::string_view name);

} // namespace android

// The apps of the phone Link is connected to, and bringing one here: its files are copied over Link, then the runner
// (`droiduin`) installs them. Link's requests are answered on the main loop, where `changed` runs too.
class PhoneApps {
public:
  // `bus` may be null: then there never is a phone. `folder` holds the copies, in our cache: one of each program, since
  // two may bring the same app at once.
  PhoneApps(SessionBus* bus, std::string folder, std::function<void()> changed);
  ~PhoneApps();
  PhoneApps(const PhoneApps&) = delete;
  PhoneApps& operator=(const PhoneApps&) = delete;

  // Link's devices, each time they change; the first connected one is the phone. Its apps are read when it is new.
  void setDevices(const std::vector<LinkDevice>& devices);

  enum class Access : std::uint8_t {
    Loading,
    Off,    // the phone keeps its apps to itself
    Asked,  // the question stands on the phone
    Denied, // its user said no
    TooOld, // its Link does not know apps yet
    Failed,
    Ready,
  };
  struct Phone {
    std::string id;
    std::string name;
    Access access = Access::Loading;
    std::vector<android::PhoneApp> apps;
  };
  [[nodiscard]] const std::optional<Phone>& phone() const noexcept { return m_phone; }
  // Reads the apps again.
  void read();
  // Asks the phone's user to show them.
  void ask();

  struct Bringing {
    std::uint64_t bytes = 0;
    std::uint64_t total = 0;
    bool installing = false;
  };
  enum class Failure : std::uint8_t { None, Copy, Room, Install };
  // `done` runs once, when the app is here or why not is known; not after stop().
  void bring(const std::string& package, std::function<void(Failure)> done);
  void stop(const std::string& package);
  [[nodiscard]] const Bringing* bringing(const std::string& package) const;

private:
  struct Copy;
  void readIndex(std::uint64_t offset, std::string text);
  void readFile(
      const std::string& device, const std::string& path, std::uint64_t offset, std::uint32_t length,
      std::function<void(std::optional<Access> refused, std::vector<std::uint8_t> data)> done
  );
  void copyNext(const std::shared_ptr<Copy>& copy);
  void install(const std::shared_ptr<Copy>& copy);
  void end(const std::shared_ptr<Copy>& copy, Failure failure);

  std::string m_folder;
  std::function<void()> m_changed;
  std::unique_ptr<sdbus::IProxy> m_link;
  std::optional<Phone> m_phone;
  std::uint64_t m_ask = 0; // a reply to an earlier look at a phone is dropped
  std::map<std::string, std::shared_ptr<Copy>> m_copies;
  // Last member: expires first.
  std::shared_ptr<void> m_alive = std::make_shared<char>();
};
