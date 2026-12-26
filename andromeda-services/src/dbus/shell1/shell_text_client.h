#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace sdbus {
  class IConnection;
  class IProxy;
} // namespace sdbus

// What the shell does with a piece of text for Andromeda's own programs: SearchWeb and ReadText of org.andromeda.Shell1.
namespace shell_text {

  inline constexpr std::size_t kSearchBytes = 2000;
  inline constexpr std::size_t kReadCharacters = 100'000;

  // The longest start of `text` that SearchWeb takes, ending with a word.
  [[nodiscard]] std::string forSearch(std::string_view text);
  // The longest start of `text` that ReadText takes, ending with a sentence or a line.
  [[nodiscard]] std::string forReading(std::string_view text);

  class Client {
  public:
    // false: the shell refused or is not there. Never runs before the call returns, nor once the client is gone.
    using Done = std::function<void(bool done)>;

    explicit Client(sdbus::IConnection& sessionBus);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    // A longer text is cut as forSearch and forReading say.
    // `activationToken` brings the browser to the front; it may be empty.
    void searchWeb(std::string_view text, const std::string& activationToken, Done done);
    void readText(std::string_view text, Done done);

  private:
    template <typename... Args> void call(const char* method, Done done, const Args&... arguments);

    sdbus::IConnection& m_bus;
    std::unique_ptr<sdbus::IProxy> m_proxy;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace shell_text
