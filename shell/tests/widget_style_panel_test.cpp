#include "config/config_types.h"
#include "i18n/i18n_service.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/accessible.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/widget_catalogue.h"
#include "shell/editor/widget_style.h"
#include "shell/editor/widget_style_panel.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "tokens/desktop_edit.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <print>
#include <string>
#include <utility>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

// Builds the settings panel of every widget the gallery offers and works a clock's by keyboard.
// WIDGET_STYLE_SHOTS=<dir> also writes each panel, <type>-<width>x<height>.rgba.
namespace {

  using desktop_edit::WidgetSettings;

  constexpr float kScale = 1.0F;

  struct Change {
    std::string key;
    WidgetSettingValue value;
  };

  // A surface with one panel on it, as the overlay keeps it.
  class Host {
  public:
    Host(RenderContext& context, std::string type, WidgetSettings settings)
        : m_context(context), m_type(std::move(type)), m_settings(std::move(settings)) {
      m_target.createOffscreen(context);
      m_target.setContentScale(1.0F);
      m_target.setLogicalSize(kSide, kSide);
      m_target.resize(kSide, kSide);
      m_root.setSize(kSide, kSide);
      m_root.setAnimationManager(&m_animations);
      m_dispatcher.setSceneRoot(&m_root);
      m_panel = std::make_unique<WidgetStylePanel>(
          m_root, m_dispatcher,
          WidgetStylePanel::Actions{
              .change = [this](const std::string& key, WidgetSettingValue value) -> std::optional<double> {
                changes.push_back({key, value});
                m_settings = desktop_edit::withSetting(m_type, m_settings, key, std::move(value));
                return std::nullopt;
              },
              .settle = [this](const std::string& key) { settled.push_back(key); },
          }
      );
      show();
    }
    ~Host() {
      m_panel.reset();
      m_dispatcher.setSceneRoot(nullptr);
      m_target.destroy();
    }

    void show() {
      m_panel->sync(
          m_target.renderer(),
          {.id = "one",
           .title = m_type,
           .specs = desktop_edit::styleSpecs(m_type, m_settings, m_config),
           .settings = m_settings,
           .width = Tokens::componentDesktopEditStyleWidth * kScale,
           .scale = kScale}
      );
      height = std::min(m_panel->fullHeight(), static_cast<float>(kSide));
      m_panel->place(m_target.renderer(), {0.0F, 0.0F, Tokens::componentDesktopEditStyleWidth * kScale, height});
    }

    void press(std::uint32_t key) {
      m_dispatcher.keyEvent(key, 0, 0, true);
      m_dispatcher.keyEvent(key, 0, 0, false);
      show();
    }
    void tab(bool backwards = false) { m_panel->cycleFocus(backwards); }

    [[nodiscard]] std::vector<AccessibleEntry> tree() { return buildAccessibleTree(m_root); }
    // The name of the control that has the focus.
    [[nodiscard]] std::string focusedName() {
      for (const AccessibleEntry& entry : tree()) {
        if (entry.focused) {
          return accessibleName(*entry.node);
        }
      }
      return {};
    }
    bool focus(std::string_view name) {
      m_panel->focusFirst();
      for (int i = 0; i < 40; ++i) {
        if (focusedName() == name) {
          return true;
        }
        tab();
      }
      return false;
    }

    void shot() {
      const char* dir = std::getenv("WIDGET_STYLE_SHOTS");
      if (dir == nullptr) {
        return;
      }
      std::vector<std::uint8_t> pixels(std::size_t{kSide} * kSide * 4);
      (void)m_context.renderScene(m_target, &m_root);
      TEST_CHECK(m_context.readPixels(m_target, pixels));
      std::ofstream(std::format("{}/{}-{}x{}.rgba", dir, m_type, kSide, kSide), std::ios::binary)
          .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    }

    static constexpr std::uint32_t kSide = 900;
    std::vector<Change> changes;
    std::vector<std::string> settled;
    float height = 0.0F;

    [[nodiscard]] WidgetStylePanel& panel() { return *m_panel; }
    [[nodiscard]] const WidgetSettings& settings() const { return m_settings; }

  private:
    RenderContext& m_context;
    RenderTarget m_target;
    AnimationManager m_animations;
    Node m_root;
    InputDispatcher m_dispatcher;
    std::string m_type;
    WidgetSettings m_settings;
    Config m_config;
    std::unique_ptr<WidgetStylePanel> m_panel;
  };

  // Every control is named, stands inside the panel and is reached by Tab.
  void everyPanelIsWhole(RenderContext& context) {
    for (const desktop_edit::CatalogueEntry& entry : desktop_edit::catalogue()) {
      if (desktop_edit::styleSpecs(entry.type, entry.newSettings, Config{}).empty()) {
        continue;
      }
      Host host(context, std::string(entry.type), entry.newSettings);
      host.shot();
      const auto tree = host.tree();
      for (const Node* node : unnamedAccessibles(tree)) {
        std::println(stderr, "{}: a {} without a name", entry.type, accessibleRoleName(node->accessible()->role));
        TEST_CHECK(false);
      }
      std::size_t controls = 0;
      const float width = Tokens::componentDesktopEditStyleWidth * kScale;
      for (const AccessibleEntry& control : tree) {
        if (!control.focusable || !control.showing) {
          continue;
        }
        ++controls;
        if (control.x < 0.0F || control.x + control.width > width + 0.5F) {
          std::println(
              stderr, "{}: {} from {} to {} of {}", entry.type, accessibleName(*control.node), control.x,
              control.x + control.width, width
          );
          TEST_CHECK(false);
        }
      }
      TEST_CHECK(controls > 0);
      host.panel().focusFirst();
      TEST_CHECK(host.panel().focused());
    }
  }

  void aClockIsSetByKeyboard(RenderContext& context) {
    Host host(context, "clock", {{"size", 80.0}});
    TEST_CHECK(host.focus("Size"));
    host.press(XKB_KEY_Right);
    TEST_CHECK(host.changes.size() == 1 && host.changes[0].key == "size");
    TEST_CHECK(std::get<double>(host.changes[0].value) > 80.0);
    // The panel keeps its focus while the value it shows changes, so the key can be held.
    TEST_CHECK(host.focusedName() == "Size");
    host.press(XKB_KEY_Right);
    TEST_CHECK(host.changes.size() == 2);
    TEST_CHECK(std::get<double>(host.changes[1].value) > std::get<double>(host.changes[0].value));

    TEST_CHECK(host.focus("Depth effect"));
    host.press(XKB_KEY_Return);
    TEST_CHECK(host.changes.back().key == "behind" && !std::get<bool>(host.changes.back().value));
    TEST_CHECK(host.focusedName() == "Depth effect");
    host.press(XKB_KEY_Return);
    TEST_CHECK(std::get<bool>(host.settings().at("behind")));
    TEST_CHECK(!host.settled.empty());

    // Tab stays in the panel, both ways.
    host.panel().focusFirst();
    const std::string first = host.focusedName();
    host.tab(true);
    TEST_CHECK(host.panel().focused() && host.focusedName() != first);
    host.tab();
    TEST_CHECK(host.focusedName() == first);
  }

  void aFaceBringsItsOwnRows(RenderContext& context) {
    for (const desktop_clock::Face& face : desktop_clock::faces()) {
      Host host(context, "clock", {{"face", std::string(face.id)}});
      TEST_CHECK(host.focus("Weight") == (face.weightMax > face.weightMin));
      TEST_CHECK(host.focus("Width") == (face.widthMax > face.widthMin));
    }
  }

} // namespace

TEST_MAIN(widget_style_panel) {
  i18n::Service::instance().init("en");
  MotionService::instance().setEnabled(false);
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  everyPanelIsWhole(context);
  aClockIsSetByKeyboard(context);
  aFaceBringsItsOwnRows(context);
  std::println("widget_style_panel_test: ok");
  return 0;
}
