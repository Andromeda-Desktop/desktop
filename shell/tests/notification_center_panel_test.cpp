// Draws the real notification center offscreen and points at it: the marks of a card under the pointer, and the line
// that says its app is quiet. NOTIFICATION_CENTER_SHOTS=dir also writes each step there as raw RGBA (name-WxH.rgba).
#include "i18n/i18n_service.h"
#include "notification/notification_manager.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/input_dispatcher.h"
#include "render/text/glyph_registry.h"
#include "shell/notification_center/notification_center_panel.h"
#include "shell/panel/panel_manager.h"
#include "tests/test_check.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/palette.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

  constexpr float kPadding = 12.0F;

  class Center {
  public:
    Center(RenderContext& context, Renderer& renderer, NotificationManager& notifications, bool light)
        : m_context(context), m_renderer(renderer), m_panel(&notifications, nullptr, nullptr, nullptr) {
      m_target.createOffscreen(context);
      m_backdrop = static_cast<Box*>(m_scene.addChild(std::make_unique<Box>()));
      m_backdrop->setFill(light ? Color{0.80F, 0.84F, 0.93F, 1.0F} : Color{0.10F, 0.11F, 0.17F, 1.0F});
      m_panel.setAnimationManager(&m_animations);
      m_panel.create();
      m_root = m_scene.addChild(m_panel.releaseRoot());
      m_root->setPosition(kPadding, kPadding);
      m_scene.setAnimationManager(&m_animations);
      m_pointer.setSceneRoot(&m_scene);
      m_width = m_panel.preferredWidth() - 2.0F * kPadding;
      settle();
    }
    ~Center() {
      m_pointer.setSceneRoot(nullptr);
      m_panel.onClose();
      m_target.destroy();
    }

    void settle() {
      m_panel.update(m_renderer);
      m_panel.layout(m_renderer, m_width, 900.0F);
      m_height = m_panel.measureContentHeight(m_renderer, m_width);
      m_panel.layout(m_renderer, m_width, m_height);
      for (int at = 0; at < 1600; at += 16) {
        m_clock += std::chrono::milliseconds(16);
        m_animations.tickAt(m_clock);
      }
    }
    void hover(const Node& node) {
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(&node, x, y);
      m_pointer.pointerEnter(x + node.width() * 0.5F, y + node.height() * 0.5F, ++m_serial);
    }
    // The first shown label that holds `text`; null for none.
    [[nodiscard]] const Label* label(const std::string& text) const {
      return static_cast<const Label*>(find(*m_root, [&text](const Node& node) {
        const auto* label = dynamic_cast<const Label*>(&node);
        return label != nullptr && label->text().contains(text);
      }));
    }
    [[nodiscard]] const Glyph* glyph(const std::string& name) const {
      return static_cast<const Glyph*>(find(*m_root, [&name](const Node& node) {
        const auto* glyph = dynamic_cast<const Glyph*>(&node);
        return glyph != nullptr && glyph->codepoint() == GlyphRegistry::lookup(name);
      }));
    }
    static float left(const Node& node) {
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(&node, x, y);
      return x;
    }

    void shot(const std::string& name) {
      constexpr float kScale = 2.0F;
      const float width = m_width + 2.0F * kPadding;
      const float height = std::ceil(m_height + 2.0F * kPadding);
      m_scene.setFrameSize(width, height);
      m_backdrop->setFrameSize(width, height);
      const auto w = static_cast<std::uint32_t>(width * kScale);
      const auto h = static_cast<std::uint32_t>(height * kScale);
      m_target.setContentScale(kScale);
      m_target.setLogicalSize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
      m_target.resize(w, h);
      TEST_CHECK(m_context.renderScene(m_target, &m_scene));
      if (const char* dir = std::getenv("NOTIFICATION_CENTER_SHOTS"); dir != nullptr) {
        std::vector<std::uint8_t> pixels(std::size_t{w} * h * 4);
        TEST_CHECK(m_context.readPixels(m_target, pixels));
        std::ofstream(std::filesystem::path(dir) / std::format("{}-{}x{}.rgba", name, w, h), std::ios::binary)
            .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
      }
    }

  private:
    static const Node* find(const Node& node, const std::function<bool(const Node&)>& match) {
      if (!node.visible()) {
        return nullptr;
      }
      if (match(node)) {
        return &node;
      }
      for (const auto& child : node.children()) {
        if (const Node* found = find(*child, match); found != nullptr) {
          return found;
        }
      }
      return nullptr;
    }

    RenderContext& m_context;
    Renderer& m_renderer;
    AnimationManager m_animations;
    std::chrono::steady_clock::time_point m_clock = std::chrono::steady_clock::now();
    RenderTarget m_target;
    Node m_scene;
    Box* m_backdrop = nullptr;
    Node* m_root = nullptr;
    NotificationCenterPanel m_panel;
    InputDispatcher m_pointer;
    std::uint32_t m_serial = 0;
    float m_width = 0.0F;
    float m_height = 0.0F;
  };

} // namespace

int main() {
  const auto dir = std::filesystem::temp_directory_path() / std::format("notification-center-{}", getpid());
  std::filesystem::create_directories(dir);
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

  NotificationManager notifications;
  const auto post = [&notifications](const char* app, const char* title, const char* body) {
    return notifications.addOrReplace(NotificationRequest{.appName = app, .summary = title, .body = body, .timeout = 0});
  };
  (void)post("Calendar", "Design review in 10 minutes", "Room 2, with the shell team");
  (void)post("Messages", "Sita", "Are we still on for lunch? I found a place near the office that takes a table for "
                                 "six without a booking, and they have a garden at the back.");

  for (const bool light : {false, true}) {
    setPalette(tokenPalette(light));
    const std::string theme = light ? "light" : "dark";
    Center center(context, renderer, notifications, light);
    TEST_CHECK(center.label("Sita") != nullptr && center.glyph("bell-off") == nullptr);

    // The marks come with the pointer, in a row from the right: clear, expand (the text is cut), quiet.
    center.hover(*center.label("Sita"));
    center.settle();
    const Glyph* clear = center.glyph("x");
    const Glyph* expand = center.glyph("chevron-down");
    const Glyph* quiet = center.glyph("bell-off");
    TEST_CHECK(clear != nullptr && expand != nullptr && quiet != nullptr);
    TEST_CHECK(Center::left(*quiet) < Center::left(*expand) && Center::left(*expand) < Center::left(*clear));
    center.shot(theme + "-1-marks");

    // A quiet app says until when on its cards; the other app does not.
    notifications.muteApp({.app = "messages", .name = "Messages", .untilEpochSec = std::time(nullptr) + 3600});
    center.settle();
    TEST_CHECK(center.label("Messages · quiet until") != nullptr && center.label("Calendar · quiet") == nullptr);
    center.shot(theme + "-2-quiet");
    notifications.unmuteApp("messages");
    center.settle();
    TEST_CHECK(center.label("quiet") == nullptr);
  }

  std::filesystem::remove_all(dir);
  return 0;
}
