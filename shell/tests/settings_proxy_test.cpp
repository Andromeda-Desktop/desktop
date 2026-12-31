// The Proxy group, Add Proxy and a proxy's own page: drawn offscreen over a fake proxy service and network, typed into
// and pressed. SETTINGS_PROXY_SHOTS=dir also writes pictures there as raw RGBA (name-WxH.rgba).
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/timer_manager.h"
#include "dbus/andromeda/proxy_service.h"
#include "dbus/network/inetwork_service.h"
#include "i18n/i18n_service.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/input_dispatcher.h"
#include "shell/settings/proxy_page.h"
#include "shell/settings/settings_content_network.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/vpn_page.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/toggle.h"
#include "ui/palette.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <linux/input-event-codes.h>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  using settings::ProxyPage;

  constexpr float kScale = 2.0F;
  constexpr float kWidth = 640.0F;
  constexpr float kMargin = 24.0F;

  class FakeNetwork final : public INetworkService {
  public:
    NetworkState now{.kind = NetworkConnectivity::Wired, .connected = true, .interfaceName = "enp3s0"};
    std::vector<SavedNetwork> saved;
    std::vector<VpnConnectionInfo> vpns{{.path = "/vpn/office", .name = "Office"}};

    void setChangeCallback(ChangeCallback /*callback*/) override {}
    void refresh() override {}
    [[nodiscard]] const NetworkState& state() const noexcept override { return now; }
    [[nodiscard]] bool hasStateSnapshot() const noexcept override { return true; }
    [[nodiscard]] const std::vector<AccessPointInfo>& accessPoints() const noexcept override { return m_aps; }
    [[nodiscard]] const std::vector<VpnConnectionInfo>& vpnConnections() const noexcept override { return vpns; }
    [[nodiscard]] const std::vector<SavedNetwork>& savedNetworks() const noexcept override { return saved; }
    void requestScan() override {}
    bool activateAccessPoint(const AccessPointInfo& /*ap*/) override { return false; }
    bool activateAccessPoint(const AccessPointInfo& /*ap*/, const std::string& /*psk*/) override { return false; }
    bool activateVpnConnection(const VpnConnectionInfo& /*vpn*/) override { return false; }
    bool deactivateVpnConnection(const VpnConnectionInfo& /*vpn*/) override { return false; }
    void setWirelessEnabled(bool /*enabled*/, WirelessEnabledCompletion /*onComplete*/) override {}
    void disconnect() override {}
    void forgetSsid(const std::string& /*ssid*/) override {}
    [[nodiscard]] bool hasSavedConnection(const std::string& /*ssid*/) const override { return false; }
    void requestConnectionDetails(ConnectionDetailsCallback callback) override { callback(std::nullopt); }
    [[nodiscard]] bool supportsAutoconnect() const noexcept override { return false; }
    bool setAutoconnect(const std::string& /*ssid*/, bool /*enabled*/, AutoconnectCompletion /*done*/) override {
      return false;
    }

  private:
    std::vector<AccessPointInfo> m_aps;
  };

  class FakeProxy final : public ProxyService {
  public:
    std::optional<ProxyList> now;
    std::vector<std::string> calls;
    std::vector<ProxyFields> given; // of each Add and Change
    std::vector<Done> pending;
    std::vector<std::pair<std::string, Checked>> checks;
    int refreshes = 0;

    [[nodiscard]] const std::optional<ProxyList>& list() const override { return now; }
    void setChangeCallback(std::function<void()> /*callback*/) override {}
    void refresh() override { ++refreshes; }
    void add(ProxyFields fields, Done done) override {
      calls.emplace_back("add");
      given.push_back(std::move(fields));
      pending.push_back(std::move(done));
    }
    void change(const std::string& id, ProxyFields fields, Done done) override {
      calls.push_back("change " + id);
      given.push_back(std::move(fields));
      pending.push_back(std::move(done));
    }
    void remove(const std::string& id, Done done) override {
      calls.push_back("remove " + id);
      pending.push_back(std::move(done));
    }
    void setSwitch(const std::string& id, bool on, Done done) override {
      calls.push_back("switch " + id + (on ? " on" : " off"));
      pending.push_back(std::move(done));
    }
    void setPassword(
        const std::string& id, const std::string& user, security::SecureBuffer password, const std::string& host,
        Done done
    ) override {
      calls.push_back("password " + id + "|" + user + "|" + std::string(password.text()) + "|" + host);
      pending.push_back(std::move(done));
    }
    void check(std::string address, Checked done) override { checks.emplace_back(std::move(address), std::move(done)); }

    void reply(std::optional<ProxyError> error = std::nullopt) {
      TEST_CHECK(!pending.empty());
      const Done done = pending.front();
      pending.erase(pending.begin());
      done(std::move(error));
    }
    void answer(std::size_t index, ProxyCheck check) { checks.at(index).second(check); }
    void refuse(std::size_t index, const std::string& words) {
      checks.at(index).second(std::unexpected(ProxyError{.invalid = true, .message = words}));
    }
  };

  ProxyEntry office() {
    return {
        .id = "a",
        .name = "Office",
        .address = "proxy.office.example:8080",
        .kind = ProxyKind::Http,
        .networks = {"wifi-office"},
        .on = true,
        .state = ProxyState::InUse
    };
  }

  ProxyList twoProxies() {
    ProxyEntry school{
        .id = "b",
        .name = "School",
        .address = "school.example:3128",
        .networks = {"wifi-eduroam"},
        .on = true,
        .state = ProxyState::Waiting
    };
    return {.proxies = {office(), school}};
  }

  std::vector<SavedNetwork> savedNetworks() {
    return {
        {.path = "/1", .uuid = "wifi-eduroam", .name = "eduroam"},
        {.path = "/2", .uuid = "wifi-home", .name = "Home"},
        {.path = "/3", .uuid = "wifi-office", .name = "Office Wi-Fi", .primary = true},
        {.path = "/4", .uuid = "wired", .name = "Ethernet", .wired = true},
    };
  }

  const Node* find(const Node& node, const std::string& text, bool whole) {
    if (!node.visible()) {
      return nullptr;
    }
    if (const auto* label = dynamic_cast<const Label*>(&node);
        label != nullptr && (whole ? label->text() == text : label->text().contains(text))) {
      return &node;
    }
    for (const auto& child : node.children()) {
      if (const Node* found = find(*child, text, whole); found != nullptr) {
        return found;
      }
    }
    return nullptr;
  }

  template <typename T> void collect(Node& node, std::vector<T*>& out) {
    if (!node.visible()) {
      return;
    }
    if (auto* found = dynamic_cast<T*>(&node); found != nullptr) {
      out.push_back(found);
    }
    for (const auto& child : node.children()) {
      collect<T>(*child, out);
    }
  }

  // The Network and VPN page as the settings window drives it.
  class Stage {
  public:
    Stage(RenderContext& context, Renderer& renderer, bool light = true)
        : m_context(context), m_renderer(renderer), m_light(light) {
      m_target.createOffscreen(context);
      network.saved = savedNetworks();
    }
    ~Stage() {
      m_pointer.setSceneRoot(nullptr);
      m_target.destroy();
    }

    FakeNetwork network;
    FakeProxy proxy;
    std::string detail;
    std::string opened;
    std::function<void()> confirmed;
    int rebuilds = 0;
    int backs = 0;

    ProxyPage page{ProxyPage::Host{
        .service = [this] { return &proxy; },
        .network = [this] { return &network; },
        .rebuild = [this] { ++rebuilds; },
        .update = [] {},
        .retitle = [this] { ++rebuilds; },
        .back = [this] { ++backs; },
    }};
    int vpnRebuilds = 0;
    settings::VpnPage vpn{{
        .network = [this] { return &network; },
        .changed = [this] { ++vpnRebuilds; },
        .back = [] {},
        .frameReady = [] {},
    }};

    void draw() {
      m_pointer.setSceneRoot(nullptr);
      m_scene = std::make_unique<Node>();
      m_backdrop = static_cast<Box*>(m_scene->addChild(std::make_unique<Box>()));
      m_backdrop->setFill(m_light ? Color{0.96F, 0.96F, 0.98F, 1.0F} : Color{0.11F, 0.11F, 0.13F, 1.0F});
      m_page = static_cast<Flex*>(m_scene->addChild(ui::column({.align = FlexAlign::Stretch, .gap = 24.0F})));
      m_page->setPosition(kMargin, kMargin);
      settings::SettingsControlFactory factory(
          settings::SettingsContentContext{
              .config = m_config,
              .configService = nullptr,
              .part = "network",
              .editingWidgetName = m_unused[0],
              .editingCapsuleGroupId = m_unused[1],
              .pendingDeleteWidgetSettingPath = m_unused[2],
              .renamingWidgetName = m_unused[3],
              .pendingGestureKey = m_unused[4],
              .pendingGestureVerb = m_unused[5],
              .actionsExpandedFor = m_unused[6],
              .expandedGroupsByPage = m_groups,
              .requestRebuild = [] {},
              .requestContentRebuild = [] {},
              .setOverride = [](std::vector<std::string>, ConfigOverrideValue) {},
          }
      );
      page.show(detail);
      settings::addSettingsNetwork(
          *m_page,
          {
              .network = &network,
              .vpn = &vpn,
              .proxy = &page,
              .detail = detail,
              .factory = &factory,
              .parts = {.open = &m_openPart, .highlight = {}, .rebuild = [] {}},
              .openDetail = [this](std::string to) { opened = std::move(to); },
              .confirm = [this](
                             std::string, std::string, std::string, std::function<void()> run
                         ) { confirmed = std::move(run); },
          }
      );
      settings::SettingsControlFactory::bindRowClicks(*m_page);
      layout();
      m_pointer.setSceneRoot(m_scene.get());
    }
    void tick() {
      page.updateShown();
      layout();
    }
    [[nodiscard]] bool shows(const std::string& text) const { return find(*m_page, text, false) != nullptr; }
    void press(const std::string& text) {
      const Node* node = find(*m_page, text, true);
      if (node == nullptr) {
        std::fprintf(stderr, "nothing to press: %s\n", text.c_str());
      }
      TEST_CHECK(node != nullptr);
      press(*node);
      tick();
    }
    [[nodiscard]] std::vector<Input*> inputs() {
      std::vector<Input*> found;
      collect<Input>(*m_page, found);
      return found;
    }
    [[nodiscard]] std::vector<Toggle*> toggles() {
      std::vector<Toggle*> found;
      collect<Toggle>(*m_page, found);
      return found;
    }
    void flip(std::size_t index) {
      const auto found = toggles();
      TEST_CHECK(index < found.size());
      press(*found[index]);
    }
    // Clicks the field and types at its end; a newline is Enter.
    void type(std::size_t index, const std::string& text) {
      const auto found = inputs();
      TEST_CHECK(index < found.size());
      press(*found[index]);
      key(XKB_KEY_End, 0);
      for (const char c : text) {
        if (c == '\n') {
          key(XKB_KEY_Return, '\r');
        } else {
          key(static_cast<std::uint32_t>(c), static_cast<std::uint32_t>(c));
        }
      }
      tick();
    }
    void shot(const std::string& name) {
      const char* dir = std::getenv("SETTINGS_PROXY_SHOTS");
      if (dir == nullptr) {
        return;
      }
      m_pointer.setSceneRoot(nullptr);
      const float width = kWidth + 2.0F * kMargin;
      const float height = std::ceil(m_height + 2.0F * kMargin);
      m_scene->setFrameSize(width, height);
      m_backdrop->setFrameSize(width, height);
      const auto w = static_cast<std::uint32_t>(width * kScale);
      const auto h = static_cast<std::uint32_t>(height * kScale);
      m_target.setContentScale(kScale);
      m_target.setLogicalSize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
      m_target.resize(w, h);
      TEST_CHECK(m_context.renderScene(m_target, m_scene.get()));
      std::vector<std::uint8_t> pixels(std::size_t{w} * h * 4);
      TEST_CHECK(m_context.readPixels(m_target, pixels));
      std::ofstream(std::filesystem::path(dir) / std::format("{}-{}x{}.rgba", name, w, h), std::ios::binary)
          .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
      m_pointer.setSceneRoot(m_scene.get());
    }

  private:
    void layout() {
      LayoutConstraints constraints;
      constraints.setExactWidth(kWidth);
      for (int turn = 0; turn < 2; ++turn) {
        m_page->setSize(kWidth, 0.0F);
        m_height = m_page->measure(m_renderer, constraints).height;
        m_page->setSize(kWidth, m_height);
        m_page->layout(m_renderer);
      }
    }
    void press(const Node& node) {
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(&node, x, y);
      x += node.width() * 0.5F;
      y += node.height() * 0.5F;
      m_pointer.pointerEnter(x, y, ++m_serial);
      for (const bool down : {true, false}) {
        m_pointer.pointerButton(x, y, BTN_LEFT, down, ++m_serial, ++m_serial, false);
      }
      for (const auto& call : DeferredCall::takePending()) {
        call();
      }
    }
    void key(std::uint32_t sym, std::uint32_t utf32) {
      m_pointer.keyEvent(sym, utf32, 0, true);
      m_pointer.keyEvent(sym, utf32, 0, false);
    }

    RenderContext& m_context;
    Renderer& m_renderer;
    bool m_light;
    Config m_config;
    std::string m_unused[7];
    std::unordered_map<std::string, std::unordered_set<std::string>> m_groups;
    std::string m_openPart;
    RenderTarget m_target;
    std::unique_ptr<Node> m_scene;
    Box* m_backdrop = nullptr;
    Flex* m_page = nullptr;
    InputDispatcher m_pointer;
    std::uint32_t m_serial = 0;
    float m_height = 0.0F;
  };

  bool waitFor(const std::function<bool()>& ready) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!ready() && std::chrono::steady_clock::now() < end) {
      TimerManager::instance().tick();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return ready();
  }

  void words() {
    const std::vector<SavedNetwork> saved = savedNetworks();
    const auto say = [&saved](ProxyState state, ProxyReason reason, std::vector<std::string> networks = {}) {
      ProxyEntry entry{.networks = std::move(networks), .state = state, .reason = reason};
      return settings::proxyStatus(entry, saved);
    };
    const std::pair<ProxyReason, const char*> reasons[] = {
        {ProxyReason::None, "Does not answer"},
        {ProxyReason::NoAnswer, "Does not answer"},
        {ProxyReason::WrongPassword, "The name or password is wrong"},
        {ProxyReason::NeedsPassword, "Needs a name and password"},
        {ProxyReason::WindowsSignIn, "Wants a Windows sign-in, which Andromeda cannot do"},
        {ProxyReason::SetupFile, "The setup file could not be used"},
    };
    for (const auto& [reason, text] : reasons) {
      TEST_CHECK(say(ProxyState::Failing, reason).words == text && say(ProxyState::Failing, reason).failing);
      // A reason says nothing unless the proxy fails.
      TEST_CHECK(say(ProxyState::Off, reason).words == "Off" && !say(ProxyState::Off, reason).failing);
      TEST_CHECK(say(ProxyState::InUse, reason).words == "In use" && !say(ProxyState::InUse, reason).failing);
      TEST_CHECK(say(ProxyState::Waiting, reason).words == "Another proxy is in use");
    }
    const auto none = ProxyReason::None;
    TEST_CHECK(say(ProxyState::InUse, none, {"wifi-office"}).words == "In use · only on Office Wi-Fi");
    TEST_CHECK(say(ProxyState::InUse, none, {"wifi-home", "gone"}).words == "In use · only on Home, A removed network");
    TEST_CHECK(say(ProxyState::Waiting, none, {"wifi-eduroam"}).words == "Waits for eduroam");
    TEST_CHECK(say(ProxyState::Waiting, none, {"wifi-eduroam", "wifi-home"}).words == "Waits for eduroam, Home");
    TEST_CHECK(say(ProxyState::Waiting, none, {"wifi-eduroam", "wifi-office"}).words == "Another proxy is in use");
  }

  void theGroupComesWithTheService(RenderContext& context, Renderer& renderer) {
    Stage stage(context, renderer);
    stage.draw();
    TEST_CHECK(stage.proxy.refreshes == 1);
    TEST_CHECK(!stage.shows("Proxy") && stage.shows("Ethernet"));

    stage.proxy.now = ProxyList{};
    stage.page.onNews();
    TEST_CHECK(stage.rebuilds == 1);
    stage.draw();
    TEST_CHECK(stage.shows("Proxy") && stage.shows("Add Proxy…") && !stage.shows("reopen"));
    TEST_CHECK(stage.proxy.refreshes == 1);

    stage.proxy.now = twoProxies();
    stage.proxy.now->foreignProxy = "http://other:1";
    stage.proxy.now->foreignGnomeProxy = "gnome.other:3128";
    stage.proxy.now->unreadable = true;
    stage.draw();
    TEST_CHECK(stage.shows("In use · only on Office Wi-Fi") && stage.shows("Waits for eduroam"));
    TEST_CHECK(!stage.shows("Apps that are open use it after you reopen them."));
    TEST_CHECK(stage.shows("Another program set a proxy (http://other:1). Apps use that one."));
    TEST_CHECK(stage.shows("GNOME's settings name another proxy (gnome.other:3128). Firefox may use that one."));
    TEST_CHECK(stage.shows("Your saved proxies could not be read. The old file was kept."));
    // The session had no relay when the page opened.
    stage.proxy.now->foreignProxy.clear();
    stage.draw();
    TEST_CHECK(stage.shows("Apps that are open use it after you reopen them."));
    stage.press("Add Proxy…");
    TEST_CHECK(stage.opened == "proxy-add");
    stage.flip(2); // the VPN's comes first
    TEST_CHECK(stage.proxy.calls.back() == "switch b off");

    // With the relay there before the page opened, nothing needs reopening.
    stage.page.hide();
    stage.proxy.now->address = "http://127.0.0.1:4000";
    stage.draw();
    TEST_CHECK(stage.proxy.refreshes == 2 && !stage.shows("reopen"));
  }

  void addProxy(RenderContext& context, Renderer& renderer) {
    Stage stage(context, renderer);
    stage.proxy.now = ProxyList{};
    stage.detail = "proxy-add";
    stage.draw();
    TEST_CHECK(stage.page.chosenNetworks() == std::vector<std::string>{"wifi-office"});
    TEST_CHECK(!stage.page.canAdd());

    // One check, a pause after the last key.
    stage.type(0, "proxy.office.example:80");
    stage.type(0, "80");
    TEST_CHECK(stage.proxy.checks.empty());
    TEST_CHECK(waitFor([&] { return !stage.proxy.checks.empty(); }));
    TEST_CHECK(stage.proxy.checks.size() == 1 && stage.proxy.checks[0].first == "proxy.office.example:8080");

    // News while the user types changes the page in place.
    const Input* address = stage.inputs()[0];
    stage.network.saved.push_back({.path = "/5", .uuid = "wifi-new", .name = "Cafe"});
    stage.page.onNews();
    stage.tick();
    TEST_CHECK(stage.rebuilds == 0 && stage.shows("Cafe"));
    TEST_CHECK(stage.inputs()[0] == address && address->value() == "proxy.office.example:8080");
    stage.proxy.now.reset();
    stage.page.onNews();
    stage.proxy.now = ProxyList{};
    stage.page.onNews();
    stage.tick();
    TEST_CHECK(stage.rebuilds == 0 && stage.inputs()[0] == address);

    // The name follows the host until the user types one.
    TEST_CHECK(stage.inputs()[1]->value() == "proxy.office.example");
    stage.type(1, "x");
    stage.type(0, "1");
    TEST_CHECK(stage.inputs()[1]->value() == "proxy.office.examplex");
    stage.page.typeName("Office");
    stage.page.typeAddress("proxy.office.example:8080");
    stage.tick();

    // Enter checks at once, and the answer for an older text is dropped.
    stage.type(0, "\n");
    stage.page.typeAddress("proxy.office.example:9090");
    stage.tick();
    stage.type(0, "\n");
    TEST_CHECK(stage.proxy.checks.size() == 3);
    stage.proxy.answer(2, {.kind = ProxyKind::Socks5, .answers = true});
    stage.proxy.answer(1, {.kind = ProxyKind::Http, .answers = false, .reason = ProxyReason::NoAnswer});
    stage.tick();
    TEST_CHECK(stage.shows("SOCKS proxy · it answers") && !stage.shows("does not answer"));

    stage.page.typeAddress("not an address");
    stage.tick();
    TEST_CHECK(!stage.page.canAdd() && !stage.shows("it answers"));
    stage.page.checkNow();
    stage.proxy.refuse(3, "that is no address");
    stage.tick();
    TEST_CHECK(stage.shows("That is no address") && !stage.page.canAdd());
    stage.press("Add");
    TEST_CHECK(stage.proxy.calls.empty());

    stage.page.typeAddress("proxy.office.example:8080");
    stage.page.checkNow();
    stage.proxy.answer(4, {.kind = ProxyKind::Http, .answers = false, .reason = ProxyReason::NoAnswer});
    stage.tick();
    TEST_CHECK(stage.shows("It does not answer from this network. You can add it anyway.") && stage.page.canAdd());

    // Every network excludes the named ones, and the reverse.
    stage.press("Home");
    TEST_CHECK((stage.page.chosenNetworks() == std::vector<std::string>{"wifi-office", "wifi-home"}));
    TEST_CHECK(stage.shows("It turns on when you join one of these"));
    stage.press("Every network");
    TEST_CHECK(stage.page.chosenNetworks().empty() && !stage.shows("It turns on when you join one of these"));
    stage.press("Ethernet");
    TEST_CHECK(stage.page.chosenNetworks() == std::vector<std::string>{"wired"});

    TEST_CHECK(!stage.shows("User name"));
    stage.press("Add…");
    TEST_CHECK(stage.shows("User name"));
    stage.type(2, "ann");
    stage.type(3, "secret");
    stage.type(4, "*.office.example, 10.0.0.0/8");
    stage.press("Add");
    TEST_CHECK(stage.proxy.calls == std::vector<std::string>{"add"});
    const ProxyFields& added = stage.proxy.given.back();
    TEST_CHECK(added.name == "Office" && added.address == "proxy.office.example:8080" && added.user == "ann");
    TEST_CHECK(added.password.text() == "secret");
    TEST_CHECK(added.networks == std::vector<std::string>{"wired"});
    TEST_CHECK((added.direct == std::vector<std::string>{"*.office.example", "10.0.0.0/8"}));
    // A call that fails, as with the keyring's question closed, leaves the password to be sent again.
    stage.proxy.reply(ProxyError{.invalid = false});
    stage.tick();
    TEST_CHECK(stage.backs == 0 && stage.inputs()[3]->value() == "secret");
    stage.press("Add");
    TEST_CHECK(stage.proxy.given.back().user == "ann" && stage.proxy.given.back().password.text() == "secret");
    stage.proxy.reply();
    TEST_CHECK(stage.backs == 1 && stage.page.form().password.empty());

    // Many networks: the first eight and Show all.
    stage.page.hide();
    for (int i = 0; i < 12; ++i) {
      stage.network.saved.push_back({.uuid = std::format("n{}", i), .name = std::format("Net {}", i)});
    }
    stage.draw();
    TEST_CHECK(stage.shows("Show all") && !stage.shows("Net 11"));
    stage.press("Show all");
    TEST_CHECK(stage.shows("Net 11") && !stage.shows("Show all"));

    // Without a connected network the choice is every network.
    stage.page.hide();
    for (SavedNetwork& network : stage.network.saved) {
      network.primary = false;
    }
    stage.draw();
    TEST_CHECK(stage.page.chosenNetworks().empty());
  }

  void theOwnPage(RenderContext& context, Renderer& renderer) {
    Stage stage(context, renderer);
    stage.proxy.now = twoProxies();
    stage.proxy.now->proxies[0].user = "ann";
    stage.detail = "proxy:Office\ta";
    stage.draw();
    TEST_CHECK(stage.shows("In use · only on Office Wi-Fi") && stage.shows("Remove") && !stage.shows("Save"));
    TEST_CHECK(stage.proxy.checks.empty() && !stage.shows("enter the password again"));
    // Fields: address, name, user, password, direct.
    TEST_CHECK(stage.inputs().size() == 5 && stage.inputs()[2]->value() == "ann");

    stage.type(3, "new");
    TEST_CHECK(stage.shows("Save"));
    stage.press("Save");
    TEST_CHECK(stage.proxy.calls.back() == "password a|ann|new|proxy.office.example:8080");
    stage.proxy.reply(ProxyError{.invalid = false});
    stage.tick();
    TEST_CHECK(stage.inputs()[3]->value() == "new");
    stage.press("Save");
    TEST_CHECK(stage.proxy.calls.back() == "password a|ann|new|proxy.office.example:8080");
    stage.proxy.reply();
    stage.tick();
    TEST_CHECK(!stage.shows("Save") && stage.page.form().password.empty() && stage.inputs()[3]->value().empty());

    stage.type(1, " 2");
    stage.press("Save");
    TEST_CHECK(stage.proxy.calls.back() == "change a");
    TEST_CHECK(stage.proxy.given.back().name == "Office 2" && !stage.proxy.given.back().address);
    TEST_CHECK(
        !stage.proxy.given.back().user && !stage.proxy.given.back().networks && !stage.proxy.given.back().direct
    );
    stage.proxy.reply();

    // Another address says first that the password is to be entered again, and is checked before it can be saved.
    stage.page.typeAddress("other.example:8080");
    stage.tick();
    TEST_CHECK(stage.shows("The address changed, so enter the password again.") && !stage.page.canSave());
    stage.page.checkNow();
    stage.proxy.answer(0, {.kind = ProxyKind::Http, .answers = false, .reason = ProxyReason::NoAnswer});
    stage.tick();
    TEST_CHECK(stage.shows("You can save it anyway.") && stage.page.canSave());
    stage.type(3, "moved");
    stage.press("Save");
    TEST_CHECK(stage.proxy.given.back().address == "other.example:8080" && stage.proxy.given.back().user == "ann");
    TEST_CHECK(stage.proxy.given.back().password.text() == "moved");
    stage.proxy.reply(ProxyError{.invalid = false});
    stage.tick();
    stage.press("Save");
    TEST_CHECK(stage.proxy.given.back().password.text() == "moved");
    stage.proxy.reply();
    stage.tick();
    TEST_CHECK(stage.proxy.pending.empty() && stage.page.form().password.empty());

    // A password for a proxy that moved elsewhere meanwhile is refused, and is not for the new address.
    stage.type(3, "old");
    stage.proxy.now->proxies[0].address = "elsewhere.example:8080";
    stage.page.onNews();
    stage.press("Save");
    TEST_CHECK(stage.proxy.calls.back() == "password a|ann|old|proxy.office.example:8080");
    stage.proxy.reply(ProxyError{.invalid = true, .message = "that is another proxy now"});
    stage.tick();
    TEST_CHECK(stage.page.form().password.empty() && stage.inputs()[3]->value().empty());

    // With the name gone the password goes too.
    stage.page.typeUser("");
    stage.tick();
    stage.press("Save");
    TEST_CHECK(stage.proxy.calls.back() == "password a|||");
    stage.proxy.reply(ProxyError{.invalid = false});
    stage.tick();
    TEST_CHECK(stage.shows("That could not be saved."));

    stage.press("Remove");
    TEST_CHECK(stage.confirmed != nullptr && stage.proxy.calls.back() != "remove a");
    stage.confirmed();
    TEST_CHECK(stage.proxy.calls.back() == "remove a");
    stage.proxy.reply();
    TEST_CHECK(stage.backs == 1);
    TEST_CHECK(stage.rebuilds == 0);
  }

  void theSignInASetupFileAsksFor(RenderContext& context, Renderer& renderer) {
    Stage stage(context, renderer);
    stage.proxy.now = twoProxies();
    ProxyEntry& entry = stage.proxy.now->proxies[0];
    entry.kind = ProxyKind::SetupFile;
    entry.address = "http://wpad/proxy.pac";
    entry.state = ProxyState::Failing;
    entry.reason = ProxyReason::NeedsPassword;
    entry.asks = "http://first.example:3128";
    stage.detail = "proxy:Office\ta";
    stage.draw();
    TEST_CHECK(stage.shows("first.example:3128 wants a name and password"));
    TEST_CHECK(stage.shows("The way to this proxy is not encrypted"));

    // With nothing typed the block follows what the service says.
    stage.proxy.now->proxies[0].asks = "https://second.example:443";
    stage.page.onNews();
    stage.tick();
    TEST_CHECK(stage.shows("second.example:443 wants") && !stage.shows("not encrypted"));

    // Fields: the sign-in's two, then address, name, direct.
    stage.type(0, "ann");
    stage.type(1, "secret");
    stage.proxy.now->proxies[0].asks = "socks5://third.example:1080";
    stage.page.onNews();
    stage.tick();
    TEST_CHECK(stage.rebuilds == 0 && stage.shows("second.example:443 wants"));
    TEST_CHECK(stage.inputs()[0]->value() == "ann" && stage.inputs()[1]->value() == "secret");
    stage.press("Sign In");
    TEST_CHECK(stage.proxy.calls.back() == "password a|ann|secret|https://second.example:443");
    stage.proxy.reply(ProxyError{.invalid = true, .message = "that is another proxy now"});
    stage.tick();
    TEST_CHECK(stage.shows("third.example:1080 wants") && stage.inputs()[1]->value().empty());
    TEST_CHECK(stage.shows("That is another proxy now") && stage.page.form().askPassword.empty());
    TEST_CHECK(stage.inputs()[0]->value() == "ann");

    // Any other failure keeps the password for another try: a closed keyring question, a refused name.
    stage.type(1, "again");
    for (const bool invalid : {false, true}) {
      stage.press("Sign In");
      TEST_CHECK(stage.proxy.calls.back() == "password a|ann|again|socks5://third.example:1080");
      stage.proxy.reply(ProxyError{.invalid = invalid, .message = "no"});
      stage.tick();
      TEST_CHECK(stage.inputs()[1]->value() == "again");
    }
    // The news of another proxy can come after the refusal.
    stage.proxy.now->proxies[0].asks = "http://fourth.example:3128";
    stage.page.onNews();
    stage.tick();
    TEST_CHECK(stage.shows("fourth.example:3128 wants") && stage.inputs()[1]->value().empty());

    stage.type(1, "last");
    stage.press("Sign In");
    stage.proxy.reply();
    stage.tick();
    TEST_CHECK(stage.page.form().askPassword.empty() && stage.inputs()[1]->value().empty());
  }

  // Each page asks to be built again only while it draws something, so what is typed on the other one stays.
  void newsLeavesTheOtherPageAlone(RenderContext& context, Renderer& renderer) {
    const auto listed = [](Stage& stage) {
      return waitFor([&stage] {
        for (const auto& call : DeferredCall::takePending()) {
          call();
        }
        return !stage.vpn.found().empty();
      });
    };
    Stage stage(context, renderer);
    stage.proxy.now = twoProxies();
    for (const char* detail : {"vpn-add", "vpn:Office\t/vpn/office"}) {
      stage.detail = detail;
      stage.draw();
      stage.page.onNews();
      TEST_CHECK(stage.rebuilds == 0);
    }
    stage.detail.clear();
    stage.draw();
    stage.page.onNews();
    TEST_CHECK(stage.rebuilds == 1);

    // The files in Downloads are listed a moment after a page opens.
    Stage proxyPage(context, renderer);
    proxyPage.vpn.show("proxy-add");
    TEST_CHECK(listed(proxyPage) && proxyPage.vpnRebuilds == 0);
    Stage list(context, renderer);
    list.vpn.show("");
    TEST_CHECK(listed(list) && list.vpnRebuilds == 1);
  }

  void theSignInSaysWhenThePasswordTravelsUnencrypted(RenderContext& context, Renderer& renderer) {
    Stage stage(context, renderer);
    stage.proxy.now = ProxyList{};
    stage.detail = "proxy-add";
    stage.draw();
    TEST_CHECK(!stage.shows("not encrypted"));
    stage.press("Add…");
    // A bare host:port is HTTP.
    TEST_CHECK(stage.shows("not encrypted"));
    stage.page.typeAddress("https://secure.example:443");
    stage.tick();
    TEST_CHECK(!stage.shows("not encrypted"));
    const auto answer = [&stage](const std::string& address, ProxyKind kind) {
      stage.page.typeAddress(address);
      stage.page.checkNow();
      stage.proxy.answer(stage.proxy.checks.size() - 1, {.kind = kind, .answers = true});
      stage.tick();
    };
    answer("https://secure.example:444", ProxyKind::Https);
    TEST_CHECK(!stage.shows("not encrypted"));
    answer("socks5://proxy.example:1080", ProxyKind::Socks5);
    TEST_CHECK(stage.shows("not encrypted"));
    answer("proxy.example:8080", ProxyKind::Http);
    TEST_CHECK(stage.shows("not encrypted"));

    // The own page of a fixed proxy, once its sign-in is open.
    stage.page.hide();
    stage.proxy.now = twoProxies();
    stage.detail = "proxy:Office\ta";
    stage.draw();
    TEST_CHECK(!stage.shows("not encrypted"));
    stage.press("Add…");
    TEST_CHECK(stage.shows("not encrypted"));
    stage.proxy.now->proxies[0].kind = ProxyKind::Https;
    stage.page.onNews();
    stage.tick();
    TEST_CHECK(stage.shows("User name") && !stage.shows("not encrypted"));
  }

  void leavingWhileAnswersAreOutstanding(RenderContext& context, Renderer& renderer) {
    Stage stage(context, renderer);
    stage.proxy.now = twoProxies();
    stage.proxy.now->proxies[0].asks = "http://first.example:3128";

    stage.detail = "proxy-add";
    stage.draw();
    stage.page.typeAddress("proxy:1");
    stage.page.checkNow();
    stage.page.hide();
    stage.proxy.answer(0, {.answers = true});
    TEST_CHECK(!stage.page.checked().has_value());

    stage.draw();
    stage.page.typeAddress("proxy:1");
    stage.page.checkNow();
    stage.proxy.answer(1, {.answers = true});
    stage.page.add();
    stage.detail.clear();
    stage.draw();
    stage.proxy.reply();
    TEST_CHECK(stage.backs == 0);

    stage.detail = "proxy:Office\ta";
    stage.draw();
    stage.type(1, "secret");
    stage.press("Sign In");
    stage.detail.clear();
    stage.draw();
    stage.proxy.reply(ProxyError{.invalid = true, .message = "late"});
    TEST_CHECK(!stage.page.error().has_value());

    // The window closes with calls outstanding.
    FakeProxy service;
    service.now = twoProxies();
    int called = 0;
    auto page = std::make_unique<ProxyPage>(ProxyPage::Host{
        .service = [&service] { return &service; },
        .network = [&stage] { return &stage.network; },
        .rebuild = [&called] { ++called; },
        .update = [&called] { ++called; },
        .retitle = [&called] { ++called; },
        .back = [&called] { ++called; },
    });
    page->show("proxy-add");
    page->typeAddress("proxy:1");
    page->checkNow();
    service.answer(0, {.answers = true});
    page->add();
    page->typeAddress("proxy:2");
    page->checkNow();
    page->switchOn("a", false);
    page->remove("a");
    page.reset();
    called = 0;
    service.answer(1, {.answers = true});
    while (!service.pending.empty()) {
      service.reply(ProxyError{.invalid = true, .message = "late"});
    }
    TEST_CHECK(called == 0);
  }

  void pictures(RenderContext& context, Renderer& renderer, bool light) {
    const std::string mode = light ? "light" : "dark";
    {
      Stage stage(context, renderer, light);
      stage.proxy.now = twoProxies();
      stage.proxy.now->foreignProxy = "http://proxy.other.example:8080";
      stage.proxy.now->foreignGnomeProxy = "gnome.other.example:3128";
      stage.draw();
      stage.shot("list-foreign-" + mode);
    }
    {
      Stage stage(context, renderer, light);
      stage.proxy.now = ProxyList{};
      stage.detail = "proxy-add";
      stage.draw();
      stage.page.typeAddress("proxy.office.example:8080");
      stage.page.typeName("Office");
      stage.page.typeDirect("*.office.example, 10.0.0.0/8");
      stage.page.checkNow();
      stage.proxy.answer(0, {.kind = ProxyKind::Http, .answers = true});
      stage.tick();
      stage.press("Add…");
      stage.shot("add-signin-" + mode);
    }
    {
      Stage stage(context, renderer, light);
      stage.proxy.now = twoProxies();
      ProxyEntry& entry = stage.proxy.now->proxies[0];
      entry.kind = ProxyKind::SetupFile;
      entry.address = "http://wpad.office.example/proxy.pac";
      entry.state = ProxyState::Failing;
      entry.reason = ProxyReason::NeedsPassword;
      entry.asks = "http://proxy.office.example:3128";
      entry.direct = {"*.office.example", "10.0.0.0/8"};
      stage.detail = "proxy:Office\ta";
      stage.draw();
      stage.shot("own-" + mode);
    }
  }

} // namespace

TEST_MAIN(settings_proxy) {
  // The VPN page lists the VPN files of Downloads: one made here, not the ones of whoever runs the test.
  std::string home = (std::filesystem::temp_directory_path() / "settings-proxy-XXXXXX").string();
  TEST_CHECK(mkdtemp(home.data()) != nullptr);
  const std::filesystem::path root(home);
  std::filesystem::create_directories(root / "Downloads");
  std::ofstream(root / "user-dirs.dirs") << "XDG_DOWNLOAD_DIR=\"" << home << "/Downloads\"\n";
  std::ofstream(root / "Downloads/office.conf") << "[Interface]\nPrivateKey = a\n\n[Peer]\nPublicKey = b\n";
  TEST_CHECK(setenv("XDG_CONFIG_HOME", home.c_str(), 1) == 0);
  i18n::Service::instance().init("en");
  words();
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  context.setTextFontFamily("Inter");
  ScaledRenderer renderer(context, kScale);
  setPalette(tokenPalette(true));
  setResolvedThemeLight(true);
  settings::g_pageBox = true; // as on every page but the home one
  theGroupComesWithTheService(context, renderer);
  addProxy(context, renderer);
  theOwnPage(context, renderer);
  theSignInASetupFileAsksFor(context, renderer);
  theSignInSaysWhenThePasswordTravelsUnencrypted(context, renderer);
  leavingWhileAnswersAreOutstanding(context, renderer);
  newsLeavesTheOtherPageAlone(context, renderer);
  for (const bool light : {true, false}) {
    setPalette(tokenPalette(light));
    setResolvedThemeLight(light);
    pictures(context, renderer, light);
  }
  std::filesystem::remove_all(root);
  return EXIT_SUCCESS;
}
