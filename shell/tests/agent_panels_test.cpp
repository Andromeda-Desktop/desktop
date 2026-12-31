// Draws the sheet that asks what an AI agent may use, and the card of a working one, offscreen, and presses them. What
// each answer sends is what the user gave: nothing before a key or a card was pressed, only the picked windows, and
// Escape is no refusal. AGENT_PANELS_SHOTS=dir also writes each step there as raw RGBA (name-WxH.rgba).
#include "agents/agent_list.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "i18n/i18n_service.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/input_dispatcher.h"
#include "shell/agents/agent_access_panel.h"
#include "shell/agents/agent_panel.h"
#include "shell/panel/panel_manager.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/box.h"
#include "ui/controls/label.h"
#include "ui/palette.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <linux/input-event-codes.h>
#include <memory>
#include <string>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  constexpr float kScale = 2.0F;

  const Node* find(const Node& node, const std::string& text) {
    if (!node.visible()) {
      return nullptr;
    }
    if (const auto* label = dynamic_cast<const Label*>(&node); label != nullptr && label->text().contains(text)) {
      return &node;
    }
    for (const auto& child : node.children()) {
      if (const Node* found = find(*child, text); found != nullptr) {
        return found;
      }
    }
    return nullptr;
  }

  class Stage {
  public:
    Stage(RenderContext& context, Renderer& renderer, Panel& panel, bool light)
        : m_context(context), m_renderer(renderer), m_panel(panel) {
      m_target.createOffscreen(context);
      m_backdrop = static_cast<Box*>(m_scene.addChild(std::make_unique<Box>()));
      m_backdrop->setFill(light ? Color{0.92F, 0.93F, 0.96F, 1.0F} : Color{0.13F, 0.13F, 0.16F, 1.0F});
      m_panel.setAnimationManager(&m_animations);
      m_panel.create();
      m_root = m_scene.addChild(m_panel.releaseRoot());
      m_root->setPosition(m_panel.contentPadding(), m_panel.contentPadding());
      m_panel.onOpen("");
      m_scene.setAnimationManager(&m_animations);
      m_pointer.setSceneRoot(&m_scene);
      settle();
    }
    ~Stage() {
      m_pointer.setSceneRoot(nullptr);
      m_panel.onClose();
      m_target.destroy();
    }

    void settle() {
      for (const auto& call : DeferredCall::takePending()) {
        call();
      }
      const float width = m_panel.preferredWidth() - 2.0F * m_panel.contentPadding();
      m_panel.update(m_renderer);
      m_panel.layout(m_renderer, width, 900.0F);
      m_height = m_panel.measureContentHeight(m_renderer, width);
      m_panel.layout(m_renderer, width, m_height);
      for (int at = 0; at < 800; at += 16) {
        m_clock += std::chrono::milliseconds(16);
        m_animations.tickAt(m_clock);
      }
    }
    [[nodiscard]] bool shows(const std::string& text) const { return find(*m_root, text) != nullptr; }
    void press(const std::string& text) {
      const Node* node = find(*m_root, text);
      TEST_CHECK(node != nullptr);
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(node, x, y);
      x += node->width() * 0.5F;
      y += node->height() * 0.5F;
      m_pointer.pointerEnter(x, y, ++m_serial);
      for (const bool down : {true, false}) {
        m_pointer.pointerButton(x, y, BTN_LEFT, down, ++m_serial, ++m_serial, false);
      }
      settle();
    }
    void key(std::uint32_t sym) {
      (void)m_panel.handleGlobalKey(sym, 0, true, false);
      settle();
    }
    void shot(const std::string& name) {
      const float width = m_panel.preferredWidth();
      const float height = std::ceil(m_height + 2.0F * m_panel.contentPadding());
      m_scene.setFrameSize(width, height);
      m_backdrop->setFrameSize(width, height);
      const auto w = static_cast<std::uint32_t>(width * kScale);
      const auto h = static_cast<std::uint32_t>(height * kScale);
      m_target.setContentScale(kScale);
      m_target.setLogicalSize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
      m_target.resize(w, h);
      TEST_CHECK(m_context.renderScene(m_target, &m_scene));
      if (const char* dir = std::getenv("AGENT_PANELS_SHOTS"); dir != nullptr) {
        std::vector<std::uint8_t> pixels(std::size_t{w} * h * 4);
        TEST_CHECK(m_context.readPixels(m_target, pixels));
        std::ofstream(std::filesystem::path(dir) / std::format("{}-{}x{}.rgba", name, w, h), std::ios::binary)
            .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
      }
    }

  private:
    RenderContext& m_context;
    Renderer& m_renderer;
    Panel& m_panel;
    AnimationManager m_animations;
    std::chrono::steady_clock::time_point m_clock = std::chrono::steady_clock::now();
    RenderTarget m_target;
    Node m_scene;
    Box* m_backdrop = nullptr;
    Node* m_root = nullptr;
    InputDispatcher m_pointer;
    std::uint32_t m_serial = 0;
    float m_height = 0.0F;
  };

  struct Answers {
    agents::List list;
    std::vector<std::string> sent;

    AgentAccessPanel panel{{
        .list = [this]() -> const agents::List& { return list; },
        .allow = [this](const std::string& agent, agents::Scope scope, const std::vector<std::string>& windows,
                        bool remember) {
          std::string line = std::format("allow {} {}", agent, agents::scopeName(scope));
          for (const std::string& window : windows) {
            line += " " + window;
          }
          sent.push_back(line + (remember ? " remember" : ""));
        },
        .refuse = [this](const std::string& agent) { sent.push_back("refuse " + agent); },
        .dismiss = [this](const std::string& agent) { sent.push_back("dismiss " + agent); },
        .closed = [] {},
    }};
  };

  agents::List question() {
    return {
        .agents = {{.id = "g1", .name = "Claude Code", .program = "fish", .cwd = "/srv/site",
                    .reason = "Check the new page in a browser and fix the layout.", .state = agents::State::Asking}},
        .windows = {{.id = "w1", .app = "firefox", .title = "New page"}, {.id = "w2", .app = "foot", .title = "Terminal"}},
    };
  }

} // namespace

TEST_MAIN(agent_panels) {
  i18n::Service::instance().init("en");
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  context.setTextFontFamily("Inter");
  ScaledRenderer renderer(context, kScale);
  PanelManager manager;

  for (const bool light : {true, false}) {
    setPalette(tokenPalette(light));
    const std::string theme = light ? "light" : "dark";
    const auto ask = [&](const auto& steps) {
      Answers answers{.list = question()};
      {
        Stage stage(context, renderer, answers.panel, light);
        steps(stage);
      }
      return answers.sent;
    };
    using Sent = std::vector<std::string>;

    TEST_CHECK(ask([&](Stage& stage) {
                 TEST_CHECK(stage.shows("Claude Code") && stage.shows("fix the layout") && stage.shows("/srv/site"));
                 stage.shot(theme + "-1-where");
                 stage.key(XKB_KEY_Return); // typed for an app before the user saw the sheet
               }) == Sent{"dismiss g1"});
    TEST_CHECK(ask([](Stage& stage) { stage.press("Don't Allow"); }) == Sent{"refuse g1"});
    TEST_CHECK(ask([](Stage& stage) {
                 stage.key(XKB_KEY_Right);
                 stage.key(XKB_KEY_Left);
                 stage.key(XKB_KEY_Return);
               }) == Sent{"allow g1 separate"});
    TEST_CHECK(ask([](Stage& stage) {
                 stage.press("All windows");
                 stage.key(XKB_KEY_Return);
               }) == Sent{"allow g1 all"});
    TEST_CHECK(ask([&](Stage& stage) {
                 stage.press("Windows you pick");
                 stage.press("Choose Windows");
                 stage.key(XKB_KEY_Return); // none picked
                 stage.press("New page");
                 stage.press("Terminal");
                 stage.press("New page");
                 stage.shot(theme + "-2-windows");
                 stage.key(XKB_KEY_Return);
               }) == Sent{"allow g1 windows w2"});
  }

  for (const bool light : {true, false}) {
    setPalette(tokenPalette(light));
    const std::string theme = light ? "light" : "dark";
    agents::List list{.agents = {
        {.id = "g1", .name = "Claude Code", .app = "Firefox", .state = agents::State::Running,
         .scope = agents::Scope::Separate, .since = std::chrono::steady_clock::now() - std::chrono::seconds(252)},
        {.id = "g2", .name = "Codex", .state = agents::State::Paused, .scope = agents::Scope::Windows},
    }};
    std::vector<std::string> sent;
    AgentPanel panel{{
        .list = [&]() -> const agents::List& { return list; },
        .pause = [&](const std::string& agent, bool pause) { sent.push_back((pause ? "pause " : "resume ") + agent); },
        .stop = [&](const std::string& agent) { sent.push_back("stop " + agent); },
        .takeOver = [&](const std::string& agent) { sent.push_back("take " + agent); },
        .pictures = [&](const std::string& agent, int, const auto&) { sent.push_back("pictures " + agent); },
    }};
    {
      Stage stage(context, renderer, panel, light);
      TEST_CHECK(stage.shows("Own desktop · Firefox · 4:12") && stage.shows("Codex"));
      TEST_CHECK(!stage.shows("Take Over"));
      stage.shot(theme + "-3-card");
      stage.press("Pause");
      stage.press("Codex");
      stage.press("Resume");
      stage.press("Stop");
    }
    panel.setPendingOpenContext("watch", false);
    TEST_CHECK(panel.preferredWidth() > 2.0F * 336.0F);
    list.agents.pop_back();
    {
      Stage stage(context, renderer, panel, light);
      TEST_CHECK(stage.shows("Smaller") && !stage.shows("Codex"));
      stage.shot(theme + "-4-watch");
      stage.press("Take Over");
    }
    TEST_CHECK(std::ranges::contains(sent, "take g1"));
    sent.resize(6);
    TEST_CHECK((sent == std::vector<std::string>{"pictures g1", "pause g1", "pictures g2", "resume g2", "stop g2",
                                                "pictures "}));
  }
  return 0;
}
