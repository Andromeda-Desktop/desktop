#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class NameOwnerWatch;
class SessionBus;

namespace sdbus {
  class IObject;
  class IProxy;
} // namespace sdbus

// The folders open in Files, for the group "Open now" of Open and Save windows. Those windows run in a process of their
// own (andromeda-files --picker), so Files tells them over D-Bus.
namespace open_folders {

  inline constexpr std::size_t kMost = 5;

  // Folders by when they were last in front of the user.
  class Recency {
  public:
    void used(const std::filesystem::path& folder);
    // `open` without repeats, the one used last first; folders never used keep their order after the others.
    [[nodiscard]] std::vector<std::filesystem::path> order(std::vector<std::filesystem::path> open) const;

  private:
    static constexpr std::size_t kKept = 100;
    std::vector<std::filesystem::path> m_newestFirst;
  };

  // Of each row that shares its label with another one, the name of the folder it is in; "" for the rest.
  [[nodiscard]] std::vector<std::string> captions(const std::vector<std::string>& labels,
                                                  const std::vector<std::filesystem::path>& folders);

  // In Files: answers with what `folders` gives. The signal carries no names, so only who asks learns them.
  class Service {
  public:
    using Folders = std::function<std::vector<std::filesystem::path>()>;
    // Runs a request once the folders can be answered: now, or after Files is up.
    using WhenUp = std::function<void(std::function<void()>)>;
    Service(SessionBus& bus, Folders folders, WhenUp whenUp);
    ~Service();
    Service(const Service&) = delete;
    Service& operator=(const Service&) = delete;

    void check(); // tells the listeners when the folders are other ones than last time

  private:
    [[nodiscard]] std::vector<std::string> uris() const;

    Folders m_folders;
    std::vector<std::string> m_last;
    std::unique_ptr<sdbus::IObject> m_object;
  };

  // In the picker: follows Files without ever starting it.
  class Client {
  public:
    Client(SessionBus& bus, std::string filesName, std::function<void()> changed);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    [[nodiscard]] const std::vector<std::filesystem::path>& folders() const noexcept { return m_shown; }

  private:
    void ownerChanged(const std::string& owner);
    void ask();
    void answered(const std::vector<std::string>& uris);
    void show(std::vector<std::filesystem::path> folders);

    SessionBus& m_bus;
    std::function<void()> m_changed;
    std::vector<std::filesystem::path> m_shown;
    std::unique_ptr<sdbus::IProxy> m_files; // the running Files by its unique name; null when it does not run
    std::size_t m_asked = 0;                // an older answer that comes late is dropped
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
    std::unique_ptr<NameOwnerWatch> m_owner;
  };

} // namespace open_folders
