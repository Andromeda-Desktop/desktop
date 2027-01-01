// Draws the real quick sheet offscreen and presses it: pages of pills and round controls, their pages, and edit mode,
// where a control changes its size, its place and its page. QUICK_SHEET_SHOTS=dir also writes each step there as raw RGBA
// (name-WxH.rgba).
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "control_center/control_center_settings.h"
#include "core/timer_manager.h"
#include "dbus/network/inetwork_service.h"
#include "i18n/i18n_service.h"
#include "idle/idle_inhibitor.h"
#include "notification/notification_manager.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/input_dispatcher.h"
#include "shell/control_center/control_center_panel.h"
#include "shell/control_center/detail/detail_pages.h"
#include "shell/control_center/sheet/quick_page.h"
#include "shell/shortcuts/shortcut_registry.h"
#include "shell/panel/panel_manager.h"
#include "system/gamma_service.h"
#include "tests/async_file_wait.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <linux/input-event-codes.h>
#include <optional>
#include <string>
#include <unistd.h>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

class QuickPageTestAccess {
public:
  struct Tile {
    std::string id;
    std::size_t page = 0;
    bool wide = false;
    float x = 0.0F; // in the sheet
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
  };

  static std::vector<Tile> tiles(const QuickPage& page) {
    std::vector<Tile> out;
    for (const auto& row : page.m_extras) {
      if (page.m_editing && !std::ranges::contains(page.m_editOrder, row.id, &quick_tiles::Tile::id)) {
        continue; // the gallery
      }
      out.push_back({.id = row.id, .page = row.page, .wide = !row.drop,
                     .x = QuickPage::offsetIn(row.card, page.m_root, false),
                     .y = QuickPage::offsetIn(row.card, page.m_root, true),
                     .width = row.card->width(), .height = row.card->height()});
    }
    return out;
  }
  static Tile tile(const QuickPage& page, std::string_view id) {
    const auto all = tiles(page);
    const auto it = std::ranges::find(all, id, &Tile::id);
    TEST_CHECK(it != all.end());
    return *it;
  }
  static Tile offered(const QuickPage& page, std::string_view id) {
    for (const auto& row : page.m_extras) {
      if (row.id == id) {
        return {.id = row.id, .x = QuickPage::offsetIn(row.card, page.m_root, false),
                .y = QuickPage::offsetIn(row.card, page.m_root, true), .width = row.card->width()};
      }
    }
    TEST_CHECK(false);
    return {};
  }
  static std::vector<std::string> order(const QuickPage& page) {
    std::vector<std::string> ids;
    for (const auto& tile : page.m_editOrder) {
      ids.push_back(quick_tiles::store(tile));
    }
    return ids;
  }
  static std::size_t pages(const QuickPage& page) { return page.m_pages.size(); }
  static std::size_t page(const QuickPage& page) { return page.m_page; }
  static float pagerHeight(const QuickPage& page) { return page.m_pager->height(); }
  static void edit(QuickPage& page, bool on) { page.setEditing(on); }
  static std::string subtitle(const QuickPage& page, std::string_view id) {
    for (const auto& row : page.m_extras) {
      if (row.id == id) {
        return row.subtitle->text();
      }
    }
    return {};
  }
  static bool holdArmed(const QuickPage& page) { return page.m_holdTimer.active(); }
};
using Access = QuickPageTestAccess;

namespace {

  class FakeNetwork final : public INetworkService {
  public:
    FakeNetwork() {
      m_state.connected = true;
      m_state.kind = NetworkConnectivity::Wireless;
      m_state.wirelessEnabled = true;
      m_state.ssid = "Akin Office";
    }
    void setChangeCallback(ChangeCallback) override {}
    void refresh() override {}
    [[nodiscard]] const NetworkState& state() const noexcept override { return m_state; }
    [[nodiscard]] bool hasStateSnapshot() const noexcept override { return true; }
    [[nodiscard]] const std::vector<AccessPointInfo>& accessPoints() const noexcept override { return m_aps; }
    [[nodiscard]] const std::vector<VpnConnectionInfo>& vpnConnections() const noexcept override { return m_vpns; }
    [[nodiscard]] const std::vector<SavedNetwork>& savedNetworks() const noexcept override { return m_saved; }
    void requestScan() override {}
    bool activateAccessPoint(const AccessPointInfo&) override { return false; }
    bool activateAccessPoint(const AccessPointInfo&, const std::string&) override { return false; }
    bool activateVpnConnection(const VpnConnectionInfo& vpn) override { return setVpn(vpn, true); }
    bool deactivateVpnConnection(const VpnConnectionInfo& vpn) override { return setVpn(vpn, false); }
    void addVpn(std::string name) { m_vpns.push_back({.path = "/" + name, .name = std::move(name)}); }
    void setWirelessEnabled(bool enabled, WirelessEnabledCompletion) override { m_state.wirelessEnabled = enabled; }
    void disconnect() override {}
    void forgetSsid(const std::string&) override {}
    [[nodiscard]] bool hasSavedConnection(const std::string&) const override { return false; }
    void requestConnectionDetails(ConnectionDetailsCallback callback) override { callback(std::nullopt); }
    [[nodiscard]] bool supportsAutoconnect() const noexcept override { return false; }
    bool setAutoconnect(const std::string&, bool, AutoconnectCompletion) override { return false; }

  private:
    bool setVpn(const VpnConnectionInfo& vpn, bool on) {
      std::ranges::find(m_vpns, vpn.path, &VpnConnectionInfo::path)->active = on;
      m_state.vpn = std::ranges::any_of(m_vpns, &VpnConnectionInfo::active) ? VpnState::Up : VpnState::Off;
      return true;
    }

    NetworkState m_state;
    std::vector<AccessPointInfo> m_aps;
    std::vector<VpnConnectionInfo> m_vpns;
    std::vector<SavedNetwork> m_saved;
  };

  constexpr float kWidth = 360.0F;
  constexpr float kPadding = 12.0F;

  // The sheet on a plain backdrop with a pointer, as the panel shows it.
  class Sheet {
  public:
    Sheet(RenderContext& context, Renderer& renderer, SheetPage& page) : m_context(context), m_renderer(renderer), m_page(page) {
      m_target.createOffscreen(context);
      auto backdrop = std::make_unique<Box>();
      m_backdrop = static_cast<Box*>(m_scene.addChild(std::move(backdrop)));
      m_root = static_cast<Flex*>(m_scene.addChild(page.create()));
      m_root->setPosition(kPadding, kPadding);
      m_scene.setAnimationManager(&m_animations);
      m_pointer.setSceneRoot(&m_scene);
      page.setActive(true);
      wait(400); // the first tiles come in behind the panel's opening
      settle();
    }
    ~Sheet() {
      m_pointer.setSceneRoot(nullptr);
      m_target.destroy();
    }

    void backdrop(const Color& color) { m_backdrop->setFill(color); }
    void setRoom(float height) { m_room = height; }
    void layout() {
      m_page.update(m_renderer);
      auto* quick = dynamic_cast<QuickPage*>(&m_page); // a detail page scrolls in the height it gets
      m_height = quick != nullptr ? std::min(m_room, std::ceil(quick->measureHeight(m_renderer, kWidth))) : 460.0F;
      m_page.layout(m_renderer, kWidth, m_height);
    }
    void frame() {
      m_clock = std::max(m_clock + std::chrono::milliseconds(16), std::chrono::steady_clock::now());
      m_animations.tickAt(m_clock);
    }
    void advance(int ms) {
      for (int at = 0; at < ms; at += 16) {
        frame();
      }
    }
    // For the page's own timers.
    void wait(int ms) {
      const auto until = std::max(m_timerClock, std::chrono::steady_clock::now()) + std::chrono::milliseconds(ms);
      while (m_timerClock < until) {
        m_timerClock += std::chrono::milliseconds(5);
        TimerManager::instance().tickAt(m_timerClock);
      }
    }
    void settle() {
      layout();
      advance(1600);
      layout();
    }
    [[nodiscard]] float height() const { return m_height; }

    // Positions are in the sheet.
    void move(float x, float y) { m_pointer.pointerMotion(x + kPadding, y + kPadding, ++m_serial); }
    void button(float x, float y, bool down) {
      m_pointer.pointerButton(x + kPadding, y + kPadding, BTN_LEFT, down, ++m_serial, ++m_serial, false);
    }
    void click(float x, float y) {
      m_pointer.pointerEnter(x + kPadding, y + kPadding, ++m_serial);
      button(x, y, true);
      button(x, y, false);
      layout();
    }
    // In steps, as a hand moves, with the layout each reorder asks for.
    void drag(float fromX, float fromY, float toX, float toY, bool release = true) {
      m_pointer.pointerEnter(fromX + kPadding, fromY + kPadding, ++m_serial);
      button(fromX, fromY, true);
      for (int i = 1; i <= 24; ++i) {
        const float t = static_cast<float>(i) / 24.0F;
        move(fromX + (toX - fromX) * t, fromY + (toY - fromY) * t);
        layout();
        frame();
      }
      if (release) {
        button(toX, toY, false);
        settle();
      }
    }

    void shot(const char* name) {
      constexpr float kScale = 2.0F;
      const float width = kWidth + 2.0F * kPadding;
      const float height = m_height + 2.0F * kPadding;
      m_scene.setFrameSize(width, height);
      m_backdrop->setFrameSize(width, height);
      const auto w = static_cast<std::uint32_t>(width * kScale);
      const auto h = static_cast<std::uint32_t>(height * kScale);
      m_target.setContentScale(kScale);
      m_target.setLogicalSize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
      m_target.resize(w, h);
      TEST_CHECK(m_context.renderScene(m_target, &m_scene));
      if (const char* dir = std::getenv("QUICK_SHEET_SHOTS"); dir != nullptr) {
        std::vector<std::uint8_t> pixels(std::size_t{w} * h * 4);
        TEST_CHECK(m_context.readPixels(m_target, pixels));
        std::ofstream(std::filesystem::path(dir) / std::format("{}-{}x{}.rgba", name, w, h), std::ios::binary)
            .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
      }
    }

  private:
    RenderContext& m_context;
    Renderer& m_renderer;
    SheetPage& m_page;
    AnimationManager m_animations;
    std::chrono::steady_clock::time_point m_clock = std::chrono::steady_clock::now(); // runs ahead of the real one
    std::chrono::steady_clock::time_point m_timerClock = std::chrono::steady_clock::now();
    RenderTarget m_target;
    Node m_scene;
    Box* m_backdrop = nullptr;
    Flex* m_root = nullptr;
    InputDispatcher m_pointer;
    std::uint32_t m_serial = 0;
    float m_height = 0.0F;
    float m_room = 4096.0F;
  };

  bool near(float a, float b) { return std::abs(a - b) < 1.0F; }

  // The launcher lists the pages without a panel; a panel opens each page of that list and no other in its place.
  void checkTabList(const ControlCenterServices& services, ConfigService& config) {
    AnimationManager animations;
    ControlCenterPanel panel(services);
    panel.setAnimationManager(&animations);
    const auto opens = [&panel](std::string_view key) {
      panel.create();
      panel.onOpen(key);
      const std::unique_ptr<Node> root = panel.releaseRoot();
      const bool open = panel.activeContext() == key;
      panel.onClose();
      return open;
    };
    const auto listsWeather = [](const std::vector<ControlCenterPanel::LauncherTabEntry>& tabs) {
      return std::ranges::contains(tabs, std::string_view("weather"), &ControlCenterPanel::LauncherTabEntry::key);
    };

    const auto listed = ControlCenterPanel::visibleTabsForLauncher(&config);
    TEST_CHECK(listsWeather(listed));
    for (const auto& tab : listed) {
      TEST_CHECK(opens(tab.key));
    }

    TEST_CHECK(config.setOverride({"weather", "enabled"}, false));
    const auto without = ControlCenterPanel::visibleTabsForLauncher(&config);
    TEST_CHECK(!listsWeather(without) && without.size() + 1 == listed.size());
    TEST_CHECK(!opens("weather"));
  }

} // namespace

TEST_MAIN(control_center_quick) {
  const auto dir = std::filesystem::temp_directory_path() / std::format("quick-sheet-{}", getpid());
  std::filesystem::create_directories(dir / "config" / "andromeda" / "shell");
  // Services a test host lacks leave their controls out, so the order is the default's with the ones it has.
  std::ofstream(dir / "config" / "andromeda" / "shell" / "config.toml") << R"([shell]
screen_time_enabled = true
[control_center]
quick_tiles = ["wifi", "bluetooth", "notification", "nightlight", "dark_mode", "lid_keep_awake", "clipboard",
               "screen_time", "wallpaper", "system", "caffeine", "session"]
)";
  ::setenv("ANDROMEDA_CONFIG_HOME", (dir / "config").c_str(), 1);
  ::setenv("ANDROMEDA_DATA_HOME", (dir / "data").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (dir / "state").c_str(), 1);
  i18n::Service::instance().init("en");

  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  context.setTextFontFamily("Inter");
  ScaledRenderer renderer(context, 2.0F);
  PanelManager manager;

  ConfigService config;
  FakeNetwork network;
  NotificationManager notifications;
  IdleInhibitor inhibitor;
  ShellWaylandConnection wayland;
  GammaService gamma(wayland);
  std::vector<std::string> opened;
  const ControlCenterServices services{.notifications = &notifications, .config = &config, .network = &network,
                                       .nightLight = &gamma, .idleInhibitor = &inhibitor};

  for (const bool light : {false, true}) {
    setPalette(tokenPalette(light));
    // The pages behind two of the pills.
    control_center::NightLightDetailPage nightLight(&config, services.shortcutServices());
    control_center::CaffeineDetailPage keepAwake(&inhibitor);
    for (const auto& [name, detail] : {std::pair<const char*, SheetPage*>{"8-night-light", &nightLight}, {"9-caffeine", &keepAwake}}) {
      Sheet body(context, renderer, *detail);
      body.backdrop(light ? Color{0.80F, 0.84F, 0.93F, 1.0F} : Color{0.10F, 0.11F, 0.17F, 1.0F});
      body.shot(std::format("{}-{}", light ? "light" : "dark", name).c_str());
      detail->onClose();
    }

    QuickPage page(services, [&opened](std::string_view tab) { opened.emplace_back(tab); });
    Sheet sheet(context, renderer, page);
    sheet.backdrop(light ? Color{0.80F, 0.84F, 0.93F, 1.0F} : Color{0.10F, 0.11F, 0.17F, 1.0F});
    const auto shot = [&](const char* name) { sheet.shot(std::format("{}-{}", light ? "light" : "dark", name).c_str()); };
    shot("1-page");

    if (light) {
      Access::edit(page, true);
      sheet.settle();
      shot("3-edit");
      Access::edit(page, false);
      page.onClose();
      continue;
    }

    // Pills half the sheet wide, three drops to the same half, and page 2 for what does not fit.
    TEST_CHECK(Access::pages(page) == 2);
    const auto wifi = Access::tile(page, "wifi");
    const auto bluetooth = Access::tile(page, "bluetooth");
    TEST_CHECK(wifi.wide && near(wifi.width, 176.0F) && near(wifi.height, 56.0F));
    TEST_CHECK(near(bluetooth.x, wifi.x + wifi.width + 8.0F) && near(bluetooth.x + bluetooth.width, kWidth));
    const auto dark = Access::tile(page, "dark_mode");
    const auto clipboard = Access::tile(page, "clipboard");
    TEST_CHECK(!dark.wide && near(dark.width, 53.0F) && near(dark.width, dark.height));
    TEST_CHECK(near(dark.x, wifi.x) && near(clipboard.x + clipboard.width, wifi.x + wifi.width));
    TEST_CHECK(near(Access::tile(page, "system").x + dark.width, kWidth));
    TEST_CHECK(near(Access::pagerHeight(page), 3.0F * 56.0F + 2.0F * 8.0F));
    TEST_CHECK(Access::tile(page, "caffeine").page == 1 && Access::tile(page, "caffeine").x > kWidth);
    TEST_CHECK(Access::subtitle(page, "wifi") == "Akin Office");
    TEST_CHECK(Access::subtitle(page, "wallpaper").empty()); // an action has no on and off

    // The disc of a pill toggles, its body opens the page behind it.
    sheet.click(wifi.x + 28.0F, wifi.y + 28.0F);
    TEST_CHECK(!network.state().wirelessEnabled && opened.empty());
    sheet.click(wifi.x + 28.0F, wifi.y + 28.0F);
    TEST_CHECK(network.state().wirelessEnabled);
    sheet.click(wifi.x + 120.0F, wifi.y + 28.0F);
    TEST_CHECK(opened == std::vector<std::string>{"detail-wifi"});
    // A drop with a page waits for a hold; one without does not.
    sheet.move(dark.x + 20.0F, dark.y + 20.0F);
    sheet.button(dark.x + 20.0F, dark.y + 20.0F, true);
    TEST_CHECK(!Access::holdArmed(page));
    sheet.move(dark.x + 60.0F, dark.y + 20.0F); // off the slop, so the release toggles nothing
    sheet.button(dark.x + 60.0F, dark.y + 20.0F, false);
    sheet.settle();
    const auto system = Access::tile(page, "system");
    sheet.move(system.x + 20.0F, system.y + 20.0F);
    sheet.button(system.x + 20.0F, system.y + 20.0F, true);
    TEST_CHECK(Access::holdArmed(page));
    sheet.move(system.x + 20.0F, system.y + 40.0F);
    TEST_CHECK(!Access::holdArmed(page));
    sheet.button(system.x + 20.0F, system.y + 40.0F, false);
    sheet.settle();
    opened.clear();
    sheet.move(system.x + 20.0F, system.y + 20.0F);
    sheet.button(system.x + 20.0F, system.y + 20.0F, true);
    sheet.wait(600);
    TEST_CHECK(opened == std::vector<std::string>{"detail-system"});
    sheet.button(system.x + 20.0F, system.y + 20.0F, false);
    sheet.settle();

    TEST_CHECK(page.handleKey(XKB_KEY_Page_Down, 0, true, false));
    sheet.settle();
    TEST_CHECK(Access::page(page) == 1);
    shot("2-page-2");
    TEST_CHECK(page.handleKey(XKB_KEY_Page_Up, 0, true, false));
    sheet.settle();

    // Edit mode shows both pages, in the same shapes.
    Access::edit(page, true);
    sheet.settle();
    shot("3-edit");
    const auto editWifi = Access::tile(page, "wifi");
    TEST_CHECK(editWifi.wide && near(editWifi.width, 168.0F));
    TEST_CHECK(near(Access::tile(page, "dark_mode").width, 50.0F));
    TEST_CHECK(Access::tile(page, "caffeine").y > Access::tile(page, "system").y + 50.0F);

    // A tap on the corner makes Bluetooth round, and Dark Mode wide.
    const auto corner = [&](std::string_view id) {
      const auto tile = Access::tile(page, id);
      return std::pair{tile.x + tile.width - 9.0F, tile.y + tile.height - 9.0F};
    };
    auto [bx, by] = corner("bluetooth");
    sheet.click(bx, by);
    sheet.advance(80);
    const float between = Access::tile(page, "bluetooth").width;
    TEST_CHECK(between > 55.0F && between < 165.0F); // the pill shrinks into the drop, it does not jump
    shot("4-resizing");
    sheet.settle();
    TEST_CHECK(!Access::tile(page, "bluetooth").wide && near(Access::tile(page, "bluetooth").width, 50.0F));
    TEST_CHECK(Access::order(page)[1] == "bluetooth:round");
    // A pull does it as well, and a pull back undoes it.
    auto [dx, dy] = corner("dark_mode");
    sheet.drag(dx, dy, dx + 60.0F, dy);
    TEST_CHECK(Access::tile(page, "dark_mode").wide);
    std::tie(dx, dy) = corner("dark_mode");
    sheet.drag(dx, dy, dx - 60.0F, dy);
    TEST_CHECK(!Access::tile(page, "dark_mode").wide);
    std::tie(bx, by) = corner("bluetooth");
    sheet.click(bx, by);
    sheet.settle();
    TEST_CHECK(Access::order(page)[1] == "bluetooth");

    // Caffeine comes from page 2 to the first place; the rest move on, and it stays where it was dropped.
    const auto caffeine = Access::tile(page, "caffeine");
    const auto first = Access::tile(page, "wifi");
    sheet.drag(caffeine.x + 80.0F, caffeine.y + 28.0F, first.x + 80.0F, first.y + 28.0F, false);
    shot("5-drag");
    sheet.button(first.x + 80.0F, first.y + 28.0F, false);
    sheet.settle();
    TEST_CHECK(Access::order(page)[0] == "caffeine" && Access::order(page)[1] == "wifi");
    TEST_CHECK(near(Access::tile(page, "caffeine").x, first.x) && near(Access::tile(page, "caffeine").y, first.y));

    // Remove and add.
    const std::size_t count = Access::order(page).size();
    const auto session = Access::tile(page, "session");
    sheet.click(session.x + 4.0F, session.y + 4.0F);
    sheet.settle();
    TEST_CHECK(Access::order(page).size() == count - 1);
    const auto offered = Access::offered(page, "session");
    sheet.click(offered.x + 20.0F, offered.y + 20.0F);
    sheet.settle();
    TEST_CHECK(Access::order(page).size() == count && Access::order(page).back() == "session");

    // A low output keeps the header and scrolls the controls.
    sheet.setRoom(320.0F);
    sheet.settle();
    TEST_CHECK(near(sheet.height(), 320.0F));
    shot("6-edit-low");
    sheet.setRoom(4096.0F);

    std::tie(bx, by) = corner("bluetooth");
    sheet.settle();
    std::tie(bx, by) = corner("bluetooth");
    sheet.click(bx, by);
    Access::edit(page, false);
    sheet.settle();
    shot("7-after");
    TEST_CHECK(Access::tile(page, "caffeine").page == 0 && !Access::tile(page, "bluetooth").wide);
    const std::vector<std::string>& stored = controlCenterSettings(config.config()).quickTiles;
    TEST_CHECK(stored.size() == count && stored[0] == "caffeine" && stored[2] == "bluetooth:round");
    // Back to the first order for the light theme.
    config.setOverride({"control_center", "quick_tiles"}, std::vector<std::string>{
        "wifi", "bluetooth", "notification", "nightlight", "dark_mode", "lid_keep_awake", "clipboard", "screen_time",
        "wallpaper", "system", "caffeine", "session"});
    page.onClose();
  }

  // VPN: no control before one is set up, then one press for the last used and a page with a switch for each.
  config.setOverride({"control_center", "quick_tiles"}, std::vector<std::string>{"wifi", "vpn", "bluetooth", "notification"});
  {
    QuickPage page(services, [](std::string_view) {});
    Sheet sheet(context, renderer, page);
    TEST_CHECK(std::ranges::none_of(Access::tiles(page), [](const Access::Tile& tile) { return tile.id == "vpn"; }));
    page.onClose();
  }
  network.addVpn("Office");
  network.addVpn("Home");
  const auto vpn = ShortcutRegistry::create("vpn", services.shortcutServices());
  TEST_CHECK(vpn->enabled() && !vpn->active() && vpn->displayLabel() == vpn->defaultLabel());
  vpn->onClick();
  TEST_CHECK(vpn->active() && vpn->displayLabel() == "Office"); // none used yet: the first
  vpn->onClick();
  TEST_CHECK(!vpn->active());
  config.setStateString("control_center", "last_vpn", "Home");
  vpn->onClick();
  TEST_CHECK(vpn->displayLabel() == "Home");
  (void)network.activateVpnConnection(network.vpnConnections()[0]);
  TEST_CHECK(vpn->displayLabel() == "Office +1");
  for (const bool light : {false, true}) {
    setPalette(tokenPalette(light));
    const Color backdrop = light ? Color{0.80F, 0.84F, 0.93F, 1.0F} : Color{0.10F, 0.11F, 0.17F, 1.0F};
    QuickPage page(services, [](std::string_view) {});
    Sheet sheet(context, renderer, page);
    sheet.backdrop(backdrop);
    TEST_CHECK(Access::tile(page, "vpn").wide);
    sheet.shot(light ? "light-10-vpn" : "dark-10-vpn");
    page.onClose();
    control_center::VpnDetailPage list(&network, &config);
    Sheet body(context, renderer, list);
    body.backdrop(backdrop);
    body.shot(light ? "light-11-vpn-page" : "dark-11-vpn-page");
    list.onClose();
  }
  vpn->onClick();
  TEST_CHECK(!vpn->active()); // one press ends both

  checkTabList(services, config);

  removeTree(dir);
  return 0;
}
