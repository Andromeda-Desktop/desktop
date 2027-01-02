// Draws the real notification center offscreen and points at it: the marks of a card under the pointer, and the line
// that says its app is quiet, the days, what a Focus held, the keys, taking a clear back, pictures
// and running tasks. NOTIFICATION_CENTER_SHOTS=dir also writes each step there as raw RGBA (name-WxH.rgba).
#include "core/input/key_modifiers.h"
#include "dbus/notification/notification_service.h"
#include "i18n/i18n_service.h"
#include "notification/notification_image.h"
#include "notification/notification_manager.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/input_dispatcher.h"
#include "render/text/glyph_registry.h"
#include "shell/notification_center/notification_center_panel.h"
#include "shell/notifications/notification_icon.h"
#include "shell/panel/panel_manager.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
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
#include <linux/input-event-codes.h>
#include <string>
#include <unistd.h>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  constexpr float kPadding = 12.0F;
  constexpr const char* kLong = "Are we still on for lunch? I found a place near the office that takes a table for six "
                                "without a booking, and they have a garden at the back.";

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
      m_panel.onOpen("");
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
    // The button that shows this glyph.
    [[nodiscard]] const Button* button(const std::string& name) const {
      for (const Node* node = glyph(name); node != nullptr; node = node->parent()) {
        if (const auto* button = dynamic_cast<const Button*>(node); button != nullptr) {
          return button;
        }
      }
      return nullptr;
    }
    void click(const Node& node) {
      hover(node);
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(&node, x, y);
      for (const bool down : {true, false}) {
        m_pointer.pointerButton(x + node.width() * 0.5F, y + node.height() * 0.5F, BTN_LEFT, down, ++m_serial, ++m_serial, false);
      }
      settle();
    }
    bool key(std::uint32_t sym, std::uint32_t modifiers = 0) {
      const bool taken = m_panel.handleGlobalKey(sym, modifiers, true, false);
      settle();
      return taken;
    }
    static float top(const Node& node) {
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(&node, x, y);
      return y;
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

TEST_MAIN(notification_center_panel) {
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
    return notifications.addOrReplace(NotificationRequest{
        .appName = app, .summary = title, .body = body, .timeout = 0,
        .category = std::string_view(app) == "Calendar" ? "event" : std::string_view(app) == "Messages" ? "im.received" : ""
    });
  };
  (void)post("Calendar", "Design review in 10 minutes", "Room 2, with the shell team");
  (void)post("Messages", "Sita", kLong);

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

    // A cleared card goes at once and comes back with Undo; so does the whole list.
    TEST_CHECK(center.label("Undo") == nullptr);
    center.hover(*center.label("Sita"));
    center.settle();
    center.click(*center.glyph("x"));
    TEST_CHECK(center.label("Sita") == nullptr && center.label("Undo") != nullptr && notifications.history().size() == 2);
    center.click(*center.label("Undo"));
    TEST_CHECK(center.label("Sita") != nullptr && center.label("Undo") == nullptr);
    center.click(*center.label("Clear All"));
    TEST_CHECK(center.label("No notifications") != nullptr && center.label("Undo") != nullptr);
    center.shot(theme + "-3-cleared");
    TEST_CHECK(center.key(XKB_KEY_z, KeyMod::Ctrl) && center.label("Design review") != nullptr && notifications.history().size() == 2);

    // The keys go down the list; Delete clears the card and the next one takes its place.
    TEST_CHECK(!center.key(XKB_KEY_Delete));
    TEST_CHECK(center.key(XKB_KEY_Down) && center.key(XKB_KEY_Right)); // Sita's whole text
    TEST_CHECK(center.glyph("chevron-up") == nullptr); // the mark waits for the pointer
    center.shot(theme + "-4-selected");
    TEST_CHECK(center.key(XKB_KEY_Left) && center.key(XKB_KEY_Delete));
    TEST_CHECK(center.label("Sita") == nullptr && center.label("Design review") != nullptr);
    TEST_CHECK(center.key(XKB_KEY_Delete) && center.label("No notifications") != nullptr);
    TEST_CHECK(notifications.history().size() == 1); // the first clear is final once another follows
    TEST_CHECK(center.key(XKB_KEY_z, KeyMod::Ctrl) && center.label("Design review") != nullptr);
    (void)post("Messages", "Sita", (std::string(kLong) + " Bye!").c_str()); // other words: a repeat is dropped
  }

  // Closing the center makes a clear final. What a Focus held is named above the list, and each earlier day once.
  setPalette(tokenPalette(false));
  {
    Center center(context, renderer, notifications, false);
    center.click(*center.label("Clear All"));
  }
  TEST_CHECK(notifications.history().empty());
  TEST_CHECK(notifications.startFocus("dnd", std::nullopt, "user"));
  for (int i = 0; i < 3; ++i) {
    (void)post(i == 0 ? "Mail" : "Messages", std::format("Held {}", i).c_str(), "while Do Not Disturb is on");
  }
  {
    Center center(context, renderer, notifications, false);
    TEST_CHECK(center.label("Do Not Disturb is on") != nullptr && center.label("3 held: Messages, Mail") != nullptr);
    TEST_CHECK(Center::top(*center.label("3 held")) < Center::top(*center.label("Held 2"))); // above the list
    center.shot("dark-5-focus");
    center.click(*center.label("Turn Off"));
    TEST_CHECK(!notifications.doNotDisturb() && center.label("3 held") == nullptr);
  }

  // Messages, then alerts, then one folded row for the rest. A folded message shows its newest lines.
  notifications.clearHistory();
  (void)post("Instagram", "maya", "sent you a reel");
  (void)post("Calendar", "Standup", "Starts at 10:00");
  (void)post("Messages", "Asha", "Hello\nAre you coming?\nWe are at the gate now");
  (void)post("Mail", "Your weekly digest", "12 new stories");
  for (const bool light : {false, true}) {
    setPalette(tokenPalette(light));
    Center center(context, renderer, notifications, light);
    const Label* chat = center.label("We are at the gate now");
    TEST_CHECK(chat != nullptr && chat->text() =="Are you coming?\nWe are at the gate now");
    TEST_CHECK(Center::top(*center.label("Asha")) < Center::top(*center.label("Reminders and Alerts")));
    TEST_CHECK(Center::top(*center.label("Standup")) < Center::top(*center.label("Mail, Instagram")));
    TEST_CHECK(center.label("maya") == nullptr && center.label("weekly digest") == nullptr);
    center.hover(*center.label("Asha"));
    center.settle();
    TEST_CHECK(center.glyph("bell-off") != nullptr);
    // The marks end above the title's letters, which start below the top of their box.
    const Button* mark = center.button("x");
    TEST_CHECK(Center::top(*mark) + mark->height() <= Center::top(*center.label("Asha")) + 2.0F);
    center.shot(light ? "light-8-sections" : "dark-8-sections");
    center.click(*center.label("Quiet"));
    TEST_CHECK(center.label("maya") != nullptr && center.label("weekly digest") != nullptr);
    center.shot(light ? "light-9-quiet-open" : "dark-9-quiet-open");
    center.click(*center.label("Quiet"));
    TEST_CHECK(center.label("maya") == nullptr);
    // The keys reach the folded row too: Asha, Standup, then Quiet.
    TEST_CHECK(center.key(XKB_KEY_Down) && center.key(XKB_KEY_Down) && center.key(XKB_KEY_Down));
    TEST_CHECK(center.key(XKB_KEY_Return) && center.label("maya") != nullptr);
    TEST_CHECK(center.key(XKB_KEY_Left) && center.label("maya") == nullptr);
    TEST_CHECK(center.key(XKB_KEY_Right) && center.label("maya") != nullptr);
    TEST_CHECK(!center.key(XKB_KEY_Delete) && center.label("maya") != nullptr);
  }

  // A picture shows across the card and an avatar stays in the tile; a running task moves its bar in place.
  notifications.clearHistory();
  const auto picture = [](std::int32_t w, std::int32_t h) {
    NotificationImageData image{.width = w, .height = h, .rowStride = w * 4, .data = {}};
    for (std::int32_t y = 0; y < h; ++y) {
      for (std::int32_t x = 0; x < w; ++x) {
        image.data.insert(image.data.end(), {static_cast<std::uint8_t>(40 + x * 160 / w), static_cast<std::uint8_t>(90 + y * 100 / h), 190, 255});
      }
    }
    return image;
  };
  TEST_CHECK(isNotificationPicture(picture(480, 270)) && isNotificationPicture(picture(200, 400)));
  TEST_CHECK(!isNotificationPicture(picture(256, 256)) && !isNotificationPicture(picture(64, 32)));
  TEST_CHECK(notificationPictureHeight(picture(480, 270), 280.0F) == 157.5F);
  TEST_CHECK(notificationPictureHeight(picture(200, 400), 280.0F) == 160.0F);
  (void)notifications.addOrReplace(NotificationRequest{.appName = "Screenshot", .summary = "Screenshot taken",
      .body = "Saved to Pictures", .timeout = 0, .icon = "/tmp/shot.png", .imageData = picture(480, 270)});
  (void)notifications.addOrReplace(NotificationRequest{.appName = "Chat", .summary = "Ramesh", .body = "On my way",
      .timeout = 0, .imageData = picture(96, 96)});
  const notification_dbus::SettingsPageExists noSettingsPage = [](std::string_view) { return false; };
  const auto step = [&notifications, &noSettingsPage](std::uint32_t id, std::int32_t percent) {
    return notification_dbus::ingestNotify(notifications, noSettingsPage, "Files", id, "", "Copying 12 items",
                                           "to Backup", {}, {{"value", sdbus::Variant(percent)}}, 0, {});
  };
  const std::uint32_t copy = step(0, 42);
  TEST_CHECK(notifications.findHistoryEntry(copy)->notification.progress == 0.42F);
  TEST_CHECK(!notifications.findHistoryEntry(step(copy, 142))->notification.progress.has_value());
  (void)step(copy, 42);
  for (const bool light : {false, true}) {
    setPalette(tokenPalette(light));
    Center center(context, renderer, notifications, light);
    center.click(*center.label("Quiet"));
    const Label* title = center.label("Copying 12 items");
    TEST_CHECK(center.label("42%") != nullptr);
    center.shot(light ? "light-6-picture" : "dark-6-picture");
    TEST_CHECK(step(copy, 80) == copy);
    center.settle();
    TEST_CHECK(center.label("80%") != nullptr && center.label("Copying 12 items") == title); // the same card
    // Cleared while it runs, the next step does not bring it back.
    center.hover(*title);
    center.settle();
    center.click(*center.glyph("x"));
    (void)step(copy, 90);
    center.settle();
    TEST_CHECK(center.label("Copying 12 items") == nullptr);
    center.click(*center.label("Undo"));
    (void)step(copy, 42);
  }

  // A web link shows as a button that names its site, after the app's own actions; one behind linked words too.
  notifications.clearHistory();
  (void)notifications.addOrReplace(NotificationRequest{.appName = "Calendar", .summary = "Design review in 10 minutes",
      .body = "Join at https://meet.example.com/abc-def.", .timeout = 0, .actions = {"snooze", "Snooze"}});
  (void)notification_dbus::ingestNotify(notifications, noSettingsPage, "Reader", 0, "", "New on the blog",
                                        "<a href=\"https://www.blog.example/new?a=1&amp;b=2\">Glass, explained</a>", {}, {}, 0, {});
  for (const bool light : {false, true}) {
    setPalette(tokenPalette(light));
    Center center(context, renderer, notifications, light);
    center.click(*center.label("Quiet"));
    const Label* open = center.label("Open meet.example.com");
    TEST_CHECK(open != nullptr && center.label("Snooze") != nullptr && Center::left(*center.label("Snooze")) < Center::left(*open));
    TEST_CHECK(center.label("Glass, explained") != nullptr && center.label("Open blog.example") != nullptr);
    center.shot(light ? "light-7-link" : "dark-7-link");
  }

  std::filesystem::remove_all(dir);
  return 0;
}
