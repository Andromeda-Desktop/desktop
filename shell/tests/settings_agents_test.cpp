// Draws the Agents page and the steps of one session offscreen, from replies as the agent service sends them, and
// presses its controls. SETTINGS_AGENTS_SHOTS=dir also writes each there as raw RGBA (name-WxH.rgba);
// SETTINGS_AGENTS_PICTURE=file.png stands for every picture.
#include "core/deferred_call.h"
#include "i18n/i18n_service.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/input_dispatcher.h"
#include "shell/settings/agents_model.h"
#include "shell/settings/settings_content_agents.h"
#include "shell/settings/settings_control_factory.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/controls/toggle.h"
#include "ui/palette.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <linux/input-event-codes.h>
#include <memory>
#include <string>
#include <vector>

namespace {

  constexpr float kScale = 2.0F;
  constexpr float kWidth = 640.0F;
  constexpr float kMargin = 24.0F;
  constexpr std::int64_t kNow = 1'767'189'600'000;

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

  void toggles(Node& node, std::vector<Toggle*>& out) {
    if (auto* toggle = dynamic_cast<Toggle*>(&node); toggle != nullptr) {
      out.push_back(toggle);
    }
    for (const auto& child : node.children()) {
      toggles(*child, out);
    }
  }

  std::string session(
      const std::string& id, const std::string& name, const std::string& scope, const std::string& apps,
      std::int64_t start, std::int64_t end, bool live
  ) {
    return std::format(
        R"({{"session":"{}","name":"{}","program":"/usr/bin/x","scope":"{}","started_ms":{},"ended_ms":{},"apps":{},"picture":"/p.png","live":{}}})",
        id, name, scope, start, end, apps, live
    );
  }

  // The agent service as the model sees it.
  struct Service {
    agents::List list;
    std::vector<std::string> sent;
    std::vector<std::function<void()>> waiting;
    std::function<void(std::string)> picture;
    std::string rules =
        R"({"ok":true,"value":{"may_ask":true,"stop_when_locked":false,"programs":[{"program":"/usr/bin/claude","name":"Claude Code"}]}})";
    std::string history;
    std::string steps;
    bool reachable = true;

    void answer() {
      for (const auto& reply : std::exchange(waiting, {})) {
        reply();
      }
    }
    [[nodiscard]] std::string replyTo(const std::string& request) const {
      return !reachable                              ? std::string()
          : request.contains(R"("history_session")") ? steps
          : request.contains(R"("history")")         ? history
          : request.contains(R"("delete_history")")  ? std::string(R"({"ok":true,"value":null})")
                                                     : rules;
    }
    AgentsModel::Hooks hooks() {
      return {
          .list = [this]() -> const agents::List& { return list; },
          .pause =
              [this](const std::string& agent, bool pause) { sent.push_back((pause ? "pause " : "resume ") + agent); },
          .stop = [this](const std::string& agent) { sent.push_back("stop " + agent); },
          .watch = [this] { sent.emplace_back("watch"); },
          .pictures =
              [this](const std::string& agent, int /*maxPixels*/, std::function<void(std::string)> got) {
                sent.push_back("pictures " + agent);
                picture = std::move(got);
              },
          .ask =
              [this](const std::string& request, std::function<void(std::string_view)> answered) {
                sent.push_back(request);
                waiting.push_back([this, request, answered = std::move(answered)] { answered(replyTo(request)); });
              },
      };
    }
  };

  class Stage {
  public:
    Stage(RenderContext& context, Renderer& renderer, AgentsModel& model, bool light)
        : m_context(context), m_renderer(renderer), m_model(model), m_light(light) {
      m_target.createOffscreen(context);
    }
    ~Stage() {
      m_pointer.setSceneRoot(nullptr);
      m_target.destroy();
    }

    std::string detail;
    std::vector<std::string> asked; // sessions to delete
    std::string copied;

    void draw() {
      m_pointer.setSceneRoot(nullptr);
      m_scene = std::make_unique<Node>();
      m_backdrop = static_cast<Box*>(m_scene->addChild(std::make_unique<Box>()));
      m_backdrop->setFill(m_light ? Color{0.96F, 0.96F, 0.98F, 1.0F} : Color{0.11F, 0.11F, 0.13F, 1.0F});
      m_page = static_cast<Flex*>(m_scene->addChild(ui::column({.align = FlexAlign::Stretch, .gap = 24.0F})));
      m_page->setPosition(kMargin, kMargin);
      m_model.show(settings::agents_page::sessionOf(detail));
      const char* picture = std::getenv("SETTINGS_AGENTS_PICTURE");
      m_live = settings::addSettingsAgents(
          *m_page,
          {
              .model = &m_model,
              .detail = detail,
              .now = kNow / 1000,
              .stopChord = "Super+Ctrl+Escape",
              .openShortcuts = [] {},
              .openDetail = [this](std::string opened) { detail = std::move(opened); },
              .appName = [](const std::string& app) { return app == "org.mozilla.firefox" ? "Firefox" : app; },
              .picture =
                  [this, picture](const std::string& /*file*/, float width, float height) {
                    auto image = ui::image({.fit = ImageFit::Contain, .width = width, .height = height});
                    if (picture != nullptr) {
                      (void)image->load(m_renderer, picture, {});
                    }
                    return image;
                  },
              .confirmDelete = [this](const std::string& session) { asked.push_back(session); },
              .copy = [this](const std::string& text) { copied = text; },
          }
      );
      settings::SettingsControlFactory::bindRowClicks(*m_page);
      tick();
      m_pointer.setSceneRoot(m_scene.get());
    }
    void tick() {
      if (!m_live.shown.expired()) {
        m_live.update(m_renderer);
      }
      LayoutConstraints constraints;
      constraints.setExactWidth(kWidth);
      m_page->setSize(kWidth, 0.0F);
      m_height = m_page->measure(m_renderer, constraints).height;
      m_page->setSize(kWidth, m_height);
      m_page->layout(m_renderer);
    }
    [[nodiscard]] bool shows(const std::string& text) const { return find(*m_page, text) != nullptr; }
    void press(const std::string& text) {
      const Node* node = find(*m_page, text);
      if (node == nullptr) {
        std::fprintf(stderr, "nothing to press: %s\n", text.c_str());
      }
      TEST_CHECK(node != nullptr);
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(node, x, y);
      press(x + node->width() * 0.5F, y + node->height() * 0.5F);
    }
    void flip(std::size_t index) {
      std::vector<Toggle*> found;
      toggles(*m_page, found);
      TEST_CHECK(index < found.size());
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(found[index], x, y);
      press(x + found[index]->width() * 0.5F, y + found[index]->height() * 0.5F);
    }
    void shot(const std::string& name) {
      const char* dir = std::getenv("SETTINGS_AGENTS_SHOTS");
      if (dir == nullptr) {
        return;
      }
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
    }

  private:
    void press(float x, float y) {
      m_pointer.pointerEnter(x, y, ++m_serial);
      for (const bool down : {true, false}) {
        m_pointer.pointerButton(x, y, BTN_LEFT, down, ++m_serial, ++m_serial, false);
      }
      for (const auto& call : DeferredCall::takePending()) {
        call();
      }
    }

    RenderContext& m_context;
    Renderer& m_renderer;
    AgentsModel& m_model;
    bool m_light;
    RenderTarget m_target;
    std::unique_ptr<Node> m_scene;
    Box* m_backdrop = nullptr;
    Flex* m_page = nullptr;
    settings::AgentAtWork m_live;
    InputDispatcher m_pointer;
    std::uint32_t m_serial = 0;
    float m_height = 0.0F;
  };

  void run(RenderContext& context, Renderer& renderer, bool light) {
    const std::string mode = light ? "light" : "dark";
    Service service;
    constexpr std::int64_t kMinute = 60'000;
    service.history = R"({"ok":true,"value":{"failed":false,"sessions":[)"
        + session("3-1", "Claude Code", "separate", R"(["org.mozilla.firefox","Files"])", kNow - 30 * kMinute,
                  kNow - 18 * kMinute, false)
        + ","
        + session("2-1", "Codex", "windows", R"(["Figures","Mail"])", kNow - 1200 * kMinute, kNow - 1196 * kMinute,
                  false)
        + "]}}";
    service.steps = session(
        "3-1", "Claude Code", "separate", R"(["org.mozilla.firefox"])", kNow - 30 * kMinute, kNow - 18 * kMinute, false
    );
    service.steps =
        R"({"ok":true,"value":)"
        + service.steps.substr(0, service.steps.size() - 1)
        + std::format(
            R"(,"steps":[{{"at_ms":{0},"action":"app.open","command":"firefox","result":"done"}},)"
            R"({{"at_ms":{0},"action":"window.input","app":"org.mozilla.firefox","title":"Sign in","result":"done",)"
            R"("steps":[{{"click":[1,2]}},{{"type":2,"count":3}},{{"press":"Down","count":4}}],"before":"/b.png","after":"/a.png"}},)"
            R"({{"at_ms":{0},"action":"window.input","app":"org.mozilla.firefox","result":"failed","done":1,)"
            R"("steps":[{{"click":[1,2]}},{{"type":9}}]}}]}}}})",
            kNow - 29 * kMinute
        );
    service.list.agents = {
        {.id = "g1",
         .name = "Claude Code",
         .app = "Figures",
         .state = agents::State::Running,
         .scope = agents::Scope::Windows,
         .since = std::chrono::steady_clock::now() - std::chrono::seconds(252)},
    };

    int drawnAnew = 0;
    AgentsModel model(service.hooks(), [&] { ++drawnAnew; }, [] {});
    Stage stage(context, renderer, model, light);
    stage.draw();
    TEST_CHECK(!stage.shows("Last 7 days")); // not known yet
    service.answer();
    if (const char* file = std::getenv("SETTINGS_AGENTS_PICTURE"); file != nullptr) {
      std::ifstream in(file, std::ios::binary);
      service.picture(std::string(std::istreambuf_iterator<char>(in), {}));
    }
    stage.draw();
    TEST_CHECK(stage.shows("Working now") && stage.shows("Figures") && stage.shows("4:12"));
    TEST_CHECK(stage.shows("Its own desktop only") && stage.shows("Own desktop · Firefox, Files"));
    stage.shot("page-" + mode);

    service.sent.clear();
    // An agent that goes from app to app, with nothing else new, leaves the page and a press on it alone.
    model.agentsChanged();
    service.answer();
    drawnAnew = 0;
    service.list.agents[0].app = "Mail";
    model.agentsChanged();
    service.answer();
    stage.tick();
    TEST_CHECK(drawnAnew == 0 && stage.shows("Mail · 4:12"));
    service.sent.clear();

    stage.press("Pause");
    stage.press("Watch");
    stage.press("Stop");
    stage.press("Ask Again");
    stage.flip(0);
    stage.flip(1);
    TEST_CHECK(
        service.sent
        == std::vector<std::string>({
            "pause g1",
            "watch",
            "stop g1",
            R"({"op":"forget_program","program":"/usr/bin/claude"})",
            R"({"may_ask":false,"op":"set_rules"})",
            R"({"op":"set_rules","stop_when_locked":true})",
        })
    );
    stage.press("Copy");
    TEST_CHECK(stage.copied == "andromeda mcp");
    stage.press("Delete All");
    TEST_CHECK(stage.asked == std::vector<std::string>{""});

    // Of the answers to several changes only the last one's counts.
    service.answer();
    const std::string kept = service.rules;
    service.rules = R"({"ok":false,"error":{"code":"x","message":"y"}})";
    model.setMayAsk(false);
    service.answer();
    service.rules = kept;
    stage.draw();
    TEST_CHECK(stage.shows("could not be saved"));

    stage.press("Own desktop · Firefox, Files");
    TEST_CHECK(settings::agents_page::sessionOf(stage.detail) == "3-1");
    stage.draw();
    service.answer();
    stage.draw();
    TEST_CHECK(stage.shows("Opened firefox") && stage.shows("Clicked · Typed 6 characters · Pressed Down ×4"));
    TEST_CHECK(stage.shows("Did not work") && !stage.shows("Typed 9 characters")); // it never came to that
    TEST_CHECK(!stage.shows("Before"));
    stage.press("Typed 6 characters");
    stage.draw();
    TEST_CHECK(stage.shows("Before") && stage.shows("After"));
    stage.shot("session-" + mode);
    stage.press("Delete This");
    TEST_CHECK(stage.asked.back() == "3-1");
    // Only the service's word makes a session gone.
    service.steps = R"({"ok":false,"error":{"code":"unavailable","message":"busy"}})";
    model.agentsChanged();
    service.answer();
    stage.draw();
    TEST_CHECK(stage.shows("could not be read") && !stage.shows("no longer kept"));
    service.steps = R"({"ok":false,"error":{"code":"not_found","message":"gone"}})";
    model.agentsChanged();
    service.answer();
    stage.draw();
    TEST_CHECK(stage.shows("no longer kept") && !stage.shows("could not be read"));

    // Nothing works, and a late answer to a page that was left draws nothing.
    stage.detail.clear();
    service.list.agents.clear();
    model.agentsChanged();
    stage.draw();
    TEST_CHECK(!stage.shows("Working now"));
    model.hide();
    service.reachable = false;
    service.answer();
    TEST_CHECK(model.trouble() != AgentsModel::Trouble::Unreachable);
    stage.draw();
    service.answer();
    stage.draw();
    TEST_CHECK(stage.shows("does not answer") && stage.shows("Any agent that speaks MCP"));
    stage.shot("unreachable-" + mode);
  }

} // namespace

TEST_MAIN(settings_agents) {
  i18n::Service::instance().init("en");
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);
  context.setTextFontFamily("Inter");
  ScaledRenderer renderer(context, kScale);
  for (const bool light : {true, false}) {
    setPalette(tokenPalette(light));
    run(context, renderer, light);
  }
  return EXIT_SUCCESS;
}
