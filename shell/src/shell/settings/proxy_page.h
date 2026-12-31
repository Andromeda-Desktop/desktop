#pragma once

#include "core/timer_manager.h"
#include "dbus/andromeda/proxy_service.h"
#include "dbus/network/network_types.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class INetworkService;

namespace settings {

  // What the Proxy group and its pages show: Add Proxy and a proxy's own page, with what the user entered on them. The
  // proxies themselves are andromeda-proxy's.
  class ProxyPage {
  public:
    // m_detail of the pages; a proxy's own page is kProxyDetail, its name, a tab and its id.
    static constexpr std::string_view kAddDetail = "proxy-add";
    static constexpr std::string_view kProxyDetail = "proxy:";

    struct Host {
      std::function<ProxyService*()> service;
      std::function<INetworkService*()> network;
      // Builds the page again.
      std::function<void()> rebuild;
      // Asks for a frame in which updateShown() runs.
      std::function<void()> update;
      // Builds the window again, for its title.
      std::function<void()> retitle;
      // Leaves Add Proxy or a proxy's own page.
      std::function<void()> back;
    };

    // What the user entered; an empty optional follows the saved proxy, or the default on Add Proxy.
    struct Form {
      std::optional<std::string> address;
      std::optional<std::string> name;
      std::optional<std::string> user;
      std::optional<std::string> direct;
      std::optional<std::vector<std::string>> networks;
      std::string password;
      bool signIn = false;      // Name and password is open.
      bool allNetworks = false; // Every network chip shows.
      // For the proxy that a setup file asks about.
      std::optional<std::string> askUser;
      std::string askPassword;
    };

    explicit ProxyPage(Host host);
    ~ProxyPage();
    ProxyPage(const ProxyPage&) = delete;
    ProxyPage& operator=(const ProxyPage&) = delete;

    // Called at each build with the page that is open; a page that is left is forgotten.
    void show(const std::string& detail);
    // Another page shows.
    void hide();
    // The proxies or the networks changed.
    void onNews();
    // The user may type here, so news must not build the page again.
    [[nodiscard]] bool holdsTyping() const;
    // The built page follows the model through `update` for as long as `shown` lives.
    void setLive(std::weak_ptr<const void> shown, std::function<void()> update);
    [[nodiscard]] bool stale() const { return m_stale; }
    void updateShown();

    [[nodiscard]] const ProxyList* list() const;
    // The proxy whose page is open; null once it was removed.
    [[nodiscard]] const ProxyEntry* entry() const;
    // Saved networks: the one in use first, Wi-Fi before wired.
    [[nodiscard]] std::vector<SavedNetwork> networks() const;
    // Apps that are open need reopening: the session had no relay when the user came to the page.
    [[nodiscard]] bool reopenNeeded() const { return m_reopen.value_or(false); }

    [[nodiscard]] const Form& form() const { return m_form; }
    [[nodiscard]] std::string address() const;
    [[nodiscard]] std::string name() const;
    [[nodiscard]] std::string user() const;
    [[nodiscard]] std::string direct() const;
    [[nodiscard]] std::vector<std::string> chosenNetworks() const;
    // Of the address as it stands: what the check read, or the saved proxy's.
    [[nodiscard]] std::optional<ProxyKind> kind() const;
    // The answer for the address as it stands.
    [[nodiscard]] const std::optional<std::expected<ProxyCheck, ProxyError>>& checked() const { return m_checked; }
    [[nodiscard]] bool addressChanged() const;
    [[nodiscard]] bool changed() const;
    [[nodiscard]] bool saving() const { return m_saving; }
    [[nodiscard]] const std::optional<ProxyError>& error() const { return m_error; }
    // The proxy that the sign-in block names; it stays while a password is typed.
    [[nodiscard]] std::string shownAsks();
    [[nodiscard]] bool signInAllowed() const;
    // A password typed for the address as it stands would reach an HTTP or SOCKS proxy unencrypted.
    [[nodiscard]] bool signInUnencrypted() const;
    [[nodiscard]] bool canAdd() const;
    [[nodiscard]] bool canSave() const;

    void typeAddress(const std::string& text);
    void typeName(const std::string& text);
    void typeUser(const std::string& text);
    void typePassword(const std::string& text);
    void typeDirect(const std::string& text);
    void typeAskUser(const std::string& text);
    void typeAskPassword(const std::string& text);
    void checkNow();
    void chooseEveryNetwork();
    void toggleNetwork(const std::string& uuid);
    void showAllNetworks();
    void openSignIn();
    void add();
    void save();
    void signIn();
    void switchOn(const std::string& id, bool on);
    void remove(const std::string& id);
    void back() { m_host.back(); }

  private:
    void clearForm();
    void noteList();
    void refreshShown();
    [[nodiscard]] ProxyService::Done finish();
    [[nodiscard]] std::string shownReceiver() const;

    Host m_host;
    std::string m_detail;
    bool m_shown = false;
    std::optional<bool> m_reopen;
    Form m_form;
    mutable std::optional<ProxyEntry> m_entry; // The last one seen, while the service restarts.
    std::string m_title;                       // The name the window's title was built with.
    std::optional<std::expected<ProxyCheck, ProxyError>> m_checked;
    Timer m_debounce;
    std::uint64_t m_text = 0;  // Counts the address texts.
    std::uint64_t m_asked = 0; // The text the last check was for.
    std::uint64_t m_page = 0;  // Counts the pages left, so their late replies change nothing.
    bool m_saving = false;
    std::optional<ProxyError> m_error;
    std::string m_shownAsks;
    std::string m_askHost;      // shownAsks() when the sign-in password was typed
    std::string m_passwordHost; // the same for the password of the form
    std::weak_ptr<const void> m_liveShown;
    std::function<void()> m_live;
    bool m_stale = false;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace settings
