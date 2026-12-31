#include "shell/settings/proxy_page.h"

#include "core/sys/secure_wipe.h"
#include "dbus/network/inetwork_service.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <utility>

namespace settings {
  namespace {

    constexpr auto kCheckPause = std::chrono::milliseconds(500);

    // The name a new proxy has until the user types one.
    std::string hostFrom(std::string_view address) {
      const std::string trimmed = StringUtils::trim(address);
      std::string_view text = trimmed;
      if (text.size() >= 4 && StringUtils::toLower(std::string(text.substr(0, 4))) == "pac+") {
        text.remove_prefix(4);
      }
      if (const auto scheme = text.find("://"); scheme != std::string_view::npos) {
        text.remove_prefix(scheme + 3);
      }
      text = text.substr(0, text.find_first_of("/?#"));
      if (const auto at = text.rfind('@'); at != std::string_view::npos) {
        text.remove_prefix(at + 1);
      }
      if (text.starts_with('[')) {
        return std::string(text.substr(1, text.find(']') - 1));
      }
      if (const auto colon = text.find(':'); colon != std::string_view::npos && colon == text.rfind(':')) {
        text = text.substr(0, colon);
      }
      return std::string(text);
    }

    std::vector<std::string> directFrom(std::string_view text) {
      std::vector<std::string> direct;
      constexpr std::string_view kBetween = ", ;\t\n";
      for (auto start = text.find_first_not_of(kBetween); start != std::string_view::npos;) {
        const auto end = text.find_first_of(kBetween, start);
        direct.emplace_back(text.substr(start, end - start));
        start = text.find_first_not_of(kBetween, end);
      }
      return direct;
    }

    std::string joined(const std::vector<std::string>& direct) {
      std::string text;
      for (const std::string& item : direct) {
        text += (text.empty() ? "" : ", ") + item;
      }
      return text;
    }

    bool sameNetworks(std::vector<std::string> a, std::vector<std::string> b) {
      std::ranges::sort(a);
      std::ranges::sort(b);
      return a == b;
    }

    // Whether an answer lets the address be saved: all but "this is no address".
    bool savable(const std::optional<std::expected<ProxyCheck, ProxyError>>& checked) {
      return checked.has_value() && (checked->has_value() || !checked->error().invalid);
    }

    void replaceSecret(std::string& held, const std::string& typed) {
      util::secureWipe(held);
      held = typed;
    }

  } // namespace

  ProxyPage::ProxyPage(Host host) : m_host(std::move(host)) {}

  ProxyPage::~ProxyPage() { clearForm(); }

  void ProxyPage::show(const std::string& detail) {
    const bool entering = !m_shown;
    m_shown = true;
    if (detail != m_detail) {
      m_detail = detail;
      ++m_page;
      clearForm();
      m_entry.reset();
      m_live = {};
      m_liveShown.reset();
    }
    if (entering) {
      m_reopen.reset();
      if (ProxyService* service = m_host.service(); service != nullptr) {
        service->refresh();
      }
    }
    noteList();
    if (const ProxyEntry* saved = entry(); saved != nullptr) {
      m_title = saved->name;
    }
  }

  void ProxyPage::hide() {
    if (!m_shown) {
      return;
    }
    m_shown = false;
    m_detail.clear();
    ++m_page;
    clearForm();
    m_entry.reset();
    m_live = {};
    m_liveShown.reset();
  }

  void ProxyPage::noteList() {
    if (const ProxyList* proxies = list(); proxies != nullptr && !m_reopen.has_value()) {
      m_reopen = proxies->address.empty();
    }
  }

  void ProxyPage::onNews() {
    if (!m_shown) {
      return;
    }
    noteList();
    // A VPN's page draws none of this, and may hold what the user types.
    if (!m_detail.empty() && m_detail != kAddDetail && !m_detail.starts_with(kProxyDetail)) {
      return;
    }
    dropRefused();
    if (!holdsTyping()) {
      m_host.rebuild();
      return;
    }
    const ProxyEntry* saved = entry();
    const bool untouched = !m_form.name
        && !m_form.address
        && !m_form.user
        && !m_form.direct
        && !m_form.networks
        && m_form.password.empty()
        && m_form.askPassword.empty()
        && !m_form.askUser;
    if (saved != nullptr && saved->name != m_title && untouched) {
      m_title = saved->name;
      m_host.retitle();
      return;
    }
    refreshShown();
  }

  bool ProxyPage::holdsTyping() const { return m_shown && (m_detail == kAddDetail || entry() != nullptr); }

  void ProxyPage::setLive(std::weak_ptr<const void> shown, std::function<void()> update) {
    m_liveShown = std::move(shown);
    m_live = std::move(update);
    m_stale = false;
  }

  void ProxyPage::refreshShown() {
    if (m_liveShown.expired()) {
      m_host.rebuild();
      return;
    }
    m_stale = true;
    m_host.update();
  }

  void ProxyPage::updateShown() {
    if (!std::exchange(m_stale, false) || m_liveShown.expired()) {
      return;
    }
    m_live();
  }

  const ProxyList* ProxyPage::list() const {
    const ProxyService* service = m_host.service();
    return service != nullptr && service->list().has_value() ? &*service->list() : nullptr;
  }

  const ProxyEntry* ProxyPage::entry() const {
    if (!m_detail.starts_with(kProxyDetail)) {
      return nullptr;
    }
    const std::string_view id = std::string_view(m_detail).substr(m_detail.find('\t') + 1);
    if (const ProxyList* proxies = list(); proxies != nullptr) {
      const auto found = std::ranges::find(proxies->proxies, id, &ProxyEntry::id);
      if (found != proxies->proxies.end()) {
        m_entry = *found;
      } else if (!m_saving) {
        // A removal of ours shows before its reply does.
        m_entry.reset();
      }
    }
    return m_entry.has_value() ? &*m_entry : nullptr;
  }

  std::vector<SavedNetwork> ProxyPage::networks() const {
    INetworkService* network = m_host.network();
    std::vector<SavedNetwork> saved = network != nullptr ? network->savedNetworks() : std::vector<SavedNetwork>{};
    std::ranges::stable_sort(saved, [](const SavedNetwork& a, const SavedNetwork& b) {
      return a.wired != b.wired ? b.wired : a.primary && !b.primary;
    });
    return saved;
  }

  std::string ProxyPage::address() const {
    const ProxyEntry* saved = entry();
    return m_form.address.value_or(saved != nullptr ? saved->address : std::string{});
  }

  std::string ProxyPage::name() const {
    if (m_form.name.has_value()) {
      return *m_form.name;
    }
    const ProxyEntry* saved = entry();
    return saved != nullptr ? saved->name : hostFrom(address());
  }

  std::string ProxyPage::user() const {
    const ProxyEntry* saved = entry();
    return m_form.user.value_or(saved != nullptr ? saved->user : std::string{});
  }

  std::string ProxyPage::direct() const {
    const ProxyEntry* saved = entry();
    return m_form.direct.value_or(saved != nullptr ? joined(saved->direct) : std::string{});
  }

  std::vector<std::string> ProxyPage::chosenNetworks() const {
    if (m_form.networks.has_value()) {
      return *m_form.networks;
    }
    if (const ProxyEntry* saved = entry(); saved != nullptr) {
      return saved->networks;
    }
    for (const SavedNetwork& network : networks()) {
      if (network.primary) {
        return {network.uuid};
      }
    }
    return {};
  }

  bool ProxyPage::addressChanged() const {
    const ProxyEntry* saved = entry();
    return saved != nullptr && StringUtils::trim(address()) != saved->address;
  }

  std::optional<ProxyKind> ProxyPage::kind() const {
    if (m_checked.has_value() && m_checked->has_value()) {
      return (*m_checked)->kind;
    }
    const ProxyEntry* saved = entry();
    return saved != nullptr && !addressChanged() ? std::optional(saved->kind) : std::nullopt;
  }

  std::string ProxyPage::shownAsks() {
    if (m_form.askPassword.empty()) {
      const ProxyEntry* saved = entry();
      m_shownAsks = saved != nullptr ? saved->asks : std::string{};
    }
    return m_shownAsks;
  }

  bool ProxyPage::signInUnencrypted() const {
    std::optional<ProxyKind> shape = kind();
    if (!shape.has_value()) {
      const std::string text = StringUtils::toLower(StringUtils::trim(address()));
      const ProxyEntry* saved = entry();
      if (text.starts_with("https://")) {
        shape = ProxyKind::Https;
      } else {
        // A bare host:port keeps a saved proxy's kind, else it is HTTP.
        shape = saved != nullptr && !text.contains("://") ? saved->kind : ProxyKind::Http;
      }
    }
    return shape == ProxyKind::Http || shape == ProxyKind::Socks5;
  }

  bool ProxyPage::signInAllowed() const {
    const ProxyEntry* saved = entry();
    const ProxyKind shape = kind().value_or(saved != nullptr ? saved->kind : ProxyKind::Http);
    if (shape == ProxyKind::Direct) {
      return false;
    }
    if (shape != ProxyKind::SetupFile) {
      return true;
    }
    // A setup file's sign-in is for the proxy it names, so there is none to enter before one asked.
    return saved != nullptr
        && saved->asks.empty()
        && !addressChanged()
        && (!saved->user.empty()
            || saved->reason == ProxyReason::WrongPassword
            || saved->reason == ProxyReason::NeedsPassword);
  }

  bool ProxyPage::canAdd() const {
    return m_detail == kAddDetail
        && !m_saving
        && !StringUtils::trim(address()).empty()
        && !StringUtils::trim(name()).empty()
        && savable(m_checked);
  }

  bool ProxyPage::changed() const {
    const ProxyEntry* saved = entry();
    return saved != nullptr
        && (name() != saved->name
            || !sameNetworks(chosenNetworks(), saved->networks)
            || directFrom(direct()) != saved->direct
            || addressChanged()
            || user() != saved->user
            || !m_form.password.empty());
  }

  bool ProxyPage::canSave() const {
    return !m_saving
        && changed()
        && !StringUtils::trim(name()).empty()
        && (!addressChanged() || (!StringUtils::trim(address()).empty() && savable(m_checked)));
  }

  void ProxyPage::typeAddress(const std::string& text) {
    if (text == address()) {
      return;
    }
    m_form.address = text;
    ++m_text;
    m_checked.reset();
    m_error.reset();
    if (StringUtils::trim(text).empty() || (entry() != nullptr && !addressChanged())) {
      m_debounce.stop();
    } else {
      m_debounce.start(kCheckPause, [this] { checkNow(); });
    }
    refreshShown();
  }

  void ProxyPage::checkNow() {
    m_debounce.stop();
    std::string text = StringUtils::trim(address());
    ProxyService* service = m_host.service();
    const ProxyEntry* saved = entry();
    if (service == nullptr || text.empty() || m_asked == m_text || (saved != nullptr && !addressChanged())) {
      return;
    }
    m_asked = m_text;
    // A change of a bare host:port keeps the proxy's kind, so the check tries that one.
    if (saved != nullptr && !text.contains("://")) {
      if (saved->kind == ProxyKind::Https) {
        text.insert(0, "https://");
      } else if (saved->kind == ProxyKind::Socks5) {
        text.insert(0, "socks5://");
      }
    }
    const std::weak_ptr<int> alive = m_alive;
    service->check(std::move(text), [this, alive, asked = m_text](std::expected<ProxyCheck, ProxyError> result) {
      if (alive.expired() || asked != m_text) {
        return;
      }
      m_checked = std::move(result);
      refreshShown();
    });
  }

  void ProxyPage::typeName(const std::string& text) {
    if (text != name()) {
      m_form.name = text;
      m_error.reset();
      refreshShown();
    }
  }

  void ProxyPage::typeUser(const std::string& text) {
    if (text != user()) {
      m_form.user = text;
      m_error.reset();
      refreshShown();
    }
  }

  void ProxyPage::typePassword(const std::string& text) {
    if (text == m_form.password) {
      return;
    }
    if (m_form.password.empty()) {
      const ProxyEntry* saved = entry();
      m_passwordHost = saved == nullptr         ? std::string{}
          : saved->kind == ProxyKind::SetupFile ? m_shownAsks
                                                : saved->address;
    }
    replaceSecret(m_form.password, text);
    m_error.reset();
    refreshShown();
  }

  void ProxyPage::typeDirect(const std::string& text) {
    if (text != direct()) {
      m_form.direct = text;
      m_error.reset();
      refreshShown();
    }
  }

  void ProxyPage::typeAskUser(const std::string& text) {
    const ProxyEntry* saved = entry();
    if (saved != nullptr && text != m_form.askUser.value_or(saved->user)) {
      m_form.askUser = text;
      m_error.reset();
      refreshShown();
    }
  }

  void ProxyPage::typeAskPassword(const std::string& text) {
    if (text == m_form.askPassword) {
      return;
    }
    if (m_form.askPassword.empty()) {
      m_askHost = m_shownAsks;
    }
    replaceSecret(m_form.askPassword, text);
    m_error.reset();
    refreshShown();
  }

  void ProxyPage::chooseEveryNetwork() {
    m_form.networks.emplace();
    refreshShown();
  }

  void ProxyPage::toggleNetwork(const std::string& uuid) {
    std::vector<std::string> chosen = chosenNetworks();
    if (std::erase(chosen, uuid) == 0) {
      chosen.push_back(uuid);
    }
    m_form.networks = std::move(chosen);
    refreshShown();
  }

  void ProxyPage::showAllNetworks() {
    m_form.allNetworks = true;
    refreshShown();
  }

  void ProxyPage::openSignIn() {
    m_form.signIn = true;
    refreshShown();
  }

  void ProxyPage::add() {
    ProxyService* service = m_host.service();
    if (service == nullptr || !canAdd()) {
      return;
    }
    ProxyFields fields;
    fields.name = StringUtils::trim(name());
    fields.address = StringUtils::trim(address());
    fields.networks = chosenNetworks();
    fields.direct = directFrom(direct());
    if (signInAllowed() && m_form.signIn) {
      if (!user().empty()) {
        fields.user = user();
      }
      if (!m_form.password.empty()) {
        fields.user = user();
        fields.password = security::SecureBuffer{std::string_view(m_form.password)};
      }
    }
    m_saving = true;
    m_error.reset();
    refreshShown();
    const std::weak_ptr<int> alive = m_alive;
    service->add(std::move(fields), [this, alive, page = m_page](std::optional<ProxyError> error) {
      if (alive.expired() || page != m_page) {
        return;
      }
      m_saving = false;
      if (error.has_value()) {
        m_error = std::move(error);
        refreshShown();
        return;
      }
      clearForm();
      m_host.back();
    });
  }

  ProxyService::Done ProxyPage::finish() {
    const std::weak_ptr<int> alive = m_alive;
    return [this, alive, page = m_page](std::optional<ProxyError> error) {
      if (alive.expired() || page != m_page) {
        return;
      }
      m_saving = false;
      if (error.has_value()) {
        m_error = std::move(error);
        dropRefused();
      } else {
        clearForm();
      }
      refreshShown();
    };
  }

  // A password refused for a receiver that has changed is not for the new one.
  void ProxyPage::dropRefused() {
    const ProxyEntry* saved = entry();
    if (saved == nullptr || m_saving || !m_error.has_value() || !m_error->invalid) {
      return;
    }
    const std::string& receiver = saved->kind == ProxyKind::SetupFile ? saved->asks : saved->address;
    if (m_askHost != receiver) {
      util::secureWipe(m_form.askPassword);
    }
    if (m_passwordHost != receiver) {
      util::secureWipe(m_form.password);
    }
  }

  void ProxyPage::save() {
    ProxyService* service = m_host.service();
    if (service == nullptr || !canSave()) {
      return;
    }
    const ProxyEntry saved = *entry();
    ProxyFields fields;
    if (name() != saved.name) {
      fields.name = StringUtils::trim(name());
    }
    if (!sameNetworks(chosenNetworks(), saved.networks)) {
      fields.networks = chosenNetworks();
    }
    if (directFrom(direct()) != saved.direct) {
      fields.direct = directFrom(direct());
    }

    // What SetPassword gets once the other keys are saved.
    struct SignIn {
      std::string user;
      security::SecureBuffer password;
      std::string host;
    };
    std::shared_ptr<SignIn> after;
    security::SecureBuffer password{std::string_view(m_form.password)};
    if (addressChanged()) {
      // Another address drops the stored password, so a new one travels in it; a setup file's link carries none.
      const bool carries = !password.empty() && kind() != ProxyKind::SetupFile;
      fields.address = StringUtils::trim(address());
      if (carries || user() != saved.user) {
        fields.user = user();
      }
      if (carries) {
        fields.password = std::move(password);
      }
    } else if (!password.empty()) {
      after = std::make_shared<SignIn>(user(), std::move(password), m_passwordHost);
    } else if (user() != saved.user) {
      if (user().empty()) {
        // No name left: the password goes with it.
        after = std::make_shared<SignIn>();
      } else {
        fields.user = user();
      }
    }

    m_saving = true;
    m_error.reset();
    refreshShown();
    const bool keys = fields.name || fields.address || fields.networks || fields.direct || fields.user;
    if (!keys) {
      service->setPassword(saved.id, after->user, std::move(after->password), after->host, finish());
      return;
    }
    service->change(
        saved.id, std::move(fields), [service, id = saved.id, after, done = finish()](std::optional<ProxyError> error) {
          if (error.has_value() || after == nullptr) {
            done(std::move(error));
            return;
          }
          service->setPassword(id, after->user, std::move(after->password), after->host, done);
        }
    );
  }

  void ProxyPage::signIn() {
    ProxyService* service = m_host.service();
    const ProxyEntry* saved = entry();
    if (service == nullptr || saved == nullptr || m_saving || m_askHost.empty() || m_form.askPassword.empty()) {
      return;
    }
    const std::string id = saved->id;
    const std::string user = m_form.askUser.value_or(saved->user);
    security::SecureBuffer password{std::string_view(m_form.askPassword)};
    m_saving = true;
    m_error.reset();
    refreshShown();
    const std::weak_ptr<int> alive = m_alive;
    service->setPassword(
        id, user, std::move(password), m_askHost, [this, alive, page = m_page](std::optional<ProxyError> error) {
          if (alive.expired() || page != m_page) {
            return;
          }
          m_saving = false;
          m_error = std::move(error);
          if (m_error.has_value()) {
            dropRefused();
          } else {
            util::secureWipe(m_form.askPassword);
            m_form.askUser.reset();
          }
          refreshShown();
        }
    );
  }

  void ProxyPage::switchOn(const std::string& id, bool on) {
    ProxyService* service = m_host.service();
    if (service == nullptr) {
      return;
    }
    const std::weak_ptr<int> alive = m_alive;
    service->setSwitch(id, on, [this, alive, page = m_page](std::optional<ProxyError> error) {
      if (alive.expired() || page != m_page || !error.has_value()) {
        return;
      }
      // The switch goes back to what the service holds.
      m_error = std::move(error);
      refreshShown();
    });
  }

  void ProxyPage::remove(const std::string& id) {
    ProxyService* service = m_host.service();
    if (service == nullptr || m_saving) {
      return;
    }
    m_saving = true;
    const std::weak_ptr<int> alive = m_alive;
    service->remove(id, [this, alive, page = m_page](std::optional<ProxyError> error) {
      if (alive.expired() || page != m_page) {
        return;
      }
      m_saving = false;
      if (error.has_value()) {
        m_error = std::move(error);
        refreshShown();
        return;
      }
      m_host.back();
    });
  }

  void ProxyPage::clearForm() {
    util::secureWipe(m_form.password);
    util::secureWipe(m_form.askPassword);
    // A pasted address can carry a sign-in.
    if (m_form.address.has_value()) {
      util::secureWipe(*m_form.address);
    }
    m_form = {};
    m_checked.reset();
    ++m_text;
    m_debounce.stop();
    m_saving = false;
    m_error.reset();
    m_shownAsks.clear();
    m_askHost.clear();
    m_passwordHost.clear();
  }

} // namespace settings
