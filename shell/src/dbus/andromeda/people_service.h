#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class SystemBus;
namespace sdbus {
  class IProxy;
}

// Switch user: the other people of this computer, from org.andromeda.System1.People. Empty while there is nobody else or
// the login service cannot keep several people logged in, so every surface shows nothing then.
class PeopleService {
public:
  struct Person {
    std::uint32_t uid = 0;
    std::string login;
    std::string name;
    bool loggedIn = false;
    bool operator==(const Person&) const = default;
  };

  explicit PeopleService(SystemBus& bus);
  ~PeopleService();

  PeopleService(const PeopleService&) = delete;
  PeopleService& operator=(const PeopleService&) = delete;

  // Runs when the list changed.
  void setChangeCallback(std::function<void()> callback) { m_changeCallback = std::move(callback); }
  // For a login screen: it comes to the front, with the user name it was opened for (empty: nobody in particular).
  void setWantedCallback(std::function<void(const std::string& login)> callback);

  // A timer or an alarm of somebody in the background went off. A login screen hears it only while it is in front.
  void setRangCallback(std::function<void(std::uint32_t uid, const std::string& name, bool alarm)> callback) {
    m_rangCallback = std::move(callback);
  }
  // From a session in the background: the person at the screen hears that this user's timer or alarm went off.
  void ring(bool alarm);

  // Logged-in people first, then who was here last.
  [[nodiscard]] const std::vector<Person>& others() const noexcept { return m_others; }
  // Asks for the list again; the last one stays until the answer.
  void refresh();

  // A switch is on its way: a second one would be refused.
  [[nodiscard]] bool switching() const noexcept { return m_switching; }
  // The service locks this session, then brings `login` or a login screen to the screen. `failed` gets the reason when
  // nothing happened. From a login screen, `loginNeeded` runs for somebody who has to log in there.
  void switchTo(const std::string& login, std::function<void(const std::string& reason)> failed,
                std::function<void()> loginNeeded = {});

private:
  void takeWanted();
  void set(std::vector<Person> others);

  std::unique_ptr<sdbus::IProxy> m_proxy;
  std::vector<Person> m_others;
  bool m_switching = false;
  std::function<void()> m_changeCallback;
  std::function<void(const std::string&)> m_wantedCallback;
  std::function<void(std::uint32_t, const std::string&, bool)> m_rangCallback;
};
