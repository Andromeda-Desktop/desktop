#include "core/deferred_call.h"
#include "i18n/i18n_service.h"
#include "notes/notes_service.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "shell/desktop/cards/notes_card.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <poll.h>
#include <print>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

// The Notes card over a real folder: it shows the file, follows it, and its check ticks the line in it.
// NOTES_CARD_SHOTS=<dir> also writes each card, <name>-400x400.rgba.
namespace {

  namespace fs = std::filesystem;
  using desktop_cards::NotesCard;
  using desktop_cards::NotesSettings;
  using desktop_cards::NotesShow;
  using desktop_widgets::WidgetSize;

  constexpr std::uint32_t kSide = 400;

  void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
  }

  std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }

  class Shown {
  public:
    Shown(RenderContext& context, NotesService& notes, WidgetSize size, NotesSettings settings) : m_context(context) {
      m_target.createOffscreen(context);
      m_target.setContentScale(1.0F);
      m_target.setLogicalSize(kSide, kSide);
      m_target.resize(kSide, kSide);
      m_card = std::make_unique<NotesCard>(size, notes, std::move(settings), nullptr);
      m_card->setAnimationManager(&m_animations);
      m_card->setUpdateCallback([this] { m_card->update(m_target.renderer()); });
      m_card->create();
      const auto units = desktop_cards::cardUnits(size);
      m_width = units.width;
      m_height = units.height;
      m_card->setBox(units.width, units.height);
      m_card->layout(m_target.renderer());
    }
    ~Shown() {
      m_card.reset();
      m_target.destroy();
    }

    // The texts on the card, from its top.
    [[nodiscard]] std::vector<std::string> texts() const {
      std::vector<std::string> out;
      collect(*m_card->root(), out);
      return out;
    }
    [[nodiscard]] bool says(std::string_view text) const { return std::ranges::contains(texts(), text); }

    // Until it says so; five seconds without anything new is a failure.
    void until(std::string_view text) const { wait(text, true); }
    void untilGone(std::string_view text) const { wait(text, false); }
    void wait(std::string_view text, bool there) const {
      while (says(text) != there) {
        pollfd fd{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0};
        if (::poll(&fd, 1, 5000) <= 0) {
          std::println(stderr, "the card still {} \"{}\"", there ? "does not say" : "says", text);
          std::exit(EXIT_FAILURE);
        }
        DeferredCall::drainWakeFd();
        for (const auto& fn : DeferredCall::takePending()) {
          fn();
        }
      }
    }

    [[nodiscard]] std::vector<AccessibleEntry> buttons() const {
      std::vector<AccessibleEntry> out = buildAccessibleTree(*m_card->root());
      std::erase_if(out, [](const AccessibleEntry& entry) {
        return !entry.showing || entry.node->accessible() == nullptr
            || entry.node->accessible()->role != AccessibleRole::Button;
      });
      return out;
    }
    void press(std::string_view name) {
      for (const AccessibleEntry& entry : buttons()) {
        if (accessibleName(*entry.node) == name) {
          InputArea* area = accessibleInputSource(const_cast<Node&>(*entry.node));
          TEST_CHECK(area != nullptr && area->activate());
          return;
        }
      }
      std::println(stderr, "no button \"{}\"", name);
      std::exit(EXIT_FAILURE);
    }

    [[nodiscard]] Input& field() const {
      Input* found = nullptr;
      const auto look = [&found](const auto& self, Node& node) -> void {
        if (auto* input = dynamic_cast<Input*>(&node); input != nullptr) {
          found = input;
        }
        for (const auto& child : node.children()) {
          self(self, *child);
        }
      };
      look(look, *m_card->root());
      TEST_CHECK(found != nullptr);
      return *found;
    }
    void clearTicked() {
      const auto action = m_card->menuAction();
      TEST_CHECK(action.has_value());
      action->run();
    }

    // Every text and check stands on the card.
    void staysOnTheCard() const {
      for (const AccessibleEntry& entry : buildAccessibleTree(*m_card->root())) {
        if (entry.showing) {
          TEST_CHECK(entry.x >= -0.5F && entry.x + entry.width <= m_width + 0.5F);
          TEST_CHECK(entry.y >= -0.5F && entry.y + entry.height <= m_height + 0.5F);
        }
      }
      inside(*m_card->root());
    }

    void shot(const char* name) {
      const char* dir = std::getenv("NOTES_CARD_SHOTS");
      if (dir == nullptr) {
        return;
      }
      std::vector<std::uint8_t> pixels(std::size_t{kSide} * kSide * 4);
      (void)m_context.renderScene(m_target, m_card->root());
      TEST_CHECK(m_context.readPixels(m_target, pixels));
      std::ofstream(std::format("{}/{}-{}x{}.rgba", dir, name, kSide, kSide), std::ios::binary)
          .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    }

  private:
    static void collect(const Node& node, std::vector<std::string>& out) {
      if (!node.visible()) {
        return;
      }
      if (const auto* label = dynamic_cast<const Label*>(&node); label != nullptr && !label->text().empty()) {
        out.emplace_back(label->text());
      }
      for (const auto& child : node.children()) {
        collect(*child, out);
      }
    }

    void inside(const Node& node) const {
      if (!node.visible()) {
        return;
      }
      if (const auto* label = dynamic_cast<const Label*>(&node); label != nullptr && !label->text().empty()) {
        float x = 0.0F;
        float y = 0.0F;
        Node::absolutePosition(label, x, y);
        TEST_CHECK(x >= 0.0F && x + label->width() <= m_width && y >= 0.0F && y + label->height() <= m_height);
      }
      for (const auto& child : node.children()) {
        inside(*child);
      }
    }

    RenderContext& m_context;
    RenderTarget m_target;
    AnimationManager m_animations;
    std::unique_ptr<NotesCard> m_card;
    float m_width = 0.0F;
    float m_height = 0.0F;
  };

} // namespace

TEST_MAIN(notes_card) {
  i18n::Service::instance().init("en");
  MotionService::instance().setEnabled(false);
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);

  const fs::path root = fs::temp_directory_path() / ("notes-card-view-" + std::to_string(getpid()));
  fs::remove_all(root);
  fs::create_directories(root);
  NotesService notes(root);
  {
    Shown card(context, notes, WidgetSize::Medium, {});
    TEST_CHECK(card.texts().empty());
    card.until("No notes yet");
    card.shot("none");

    const fs::path trip = root / "Trip.md";
    write(
        trip,
        "# Weekend trip\n\n- [x] Book the train\n- [ ] Pack the tent @2020-01-01 #key\n"
        "A long line about the way there, the second change of trains and what to do when the first one is late, "
        "which is longer than the card is wide and takes the rest of it.\n- [ ] Call Asha\n"
    );
    card.until("Weekend trip");
    TEST_CHECK(card.says("Book the train") && card.says("Pack the tent"));
    card.staysOnTheCard();
    card.shot("medium");

    // The check ticks the line in the file, and the card shows the file.
    card.press("Tick Pack the tent");
    card.until("Weekend trip");
    while (!read(trip).contains("- [x] Pack the tent")) {
      ::usleep(10000);
    }
    for (int i = 0; i < 200
         && !std::ranges::contains(
                        card.buttons(), "Untick Pack the tent",
                        [](const auto& entry) { return accessibleName(*entry.node); }
         );
         ++i) {
      pollfd fd{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0};
      (void)::poll(&fd, 1, 50);
      DeferredCall::drainWakeFd();
      for (const auto& fn : DeferredCall::takePending()) {
        fn();
      }
    }
    card.press("Untick Pack the tent");
    TEST_CHECK(read(trip).contains("- [x] Book the train"));

    // Two cards read the same folder; each says its own.
    write(
        root / "Work" / "Launch.md",
        "# Launch\n- [ ] Write the page #key\n- [ ] Tell Priya #key\n- [ ] Test the update on a clean machine #key\n"
        "- [ ] Book the room #key\n- plain\n## Later\n- [ ] Thank everyone\nA paragraph that says a little more.\n"
    );
    Shown points(context, notes, WidgetSize::Medium, {.show = NotesShow::Points});
    points.until("Key points");
    points.staysOnTheCard();
    points.shot("points");
    Shown small(context, notes, WidgetSize::Small, {.show = NotesShow::One, .note = "Work/Launch.md"});
    small.until("Launch");
    small.staysOnTheCard();
    // The small card is one button.
    TEST_CHECK(small.buttons().size() == 1);
    small.shot("small");
    Shown large(context, notes, WidgetSize::Large, {.show = NotesShow::One, .note = "Work/Launch.md"});
    large.until("Thank everyone");
    large.staysOnTheCard();
    large.shot("large");
    fs::remove(root / "Work" / "Launch.md");
    small.until("This note is gone");
    small.shot("gone");
    TEST_CHECK(notes.running());

    // A list of tasks: the first one makes its note, and a typed time goes with its task.
    const auto typeIn = [](Shown& list, std::string_view typed) {
      list.field().setValue(typed);
      list.field().inputArea()->dispatchKey(XKB_KEY_Return, '\r', 0, true);
    };
    Shown list(context, notes, WidgetSize::Medium, {.show = NotesShow::Tasks, .list = "To-do"});
    list.until("Nothing to do");
    list.staysOnTheCard();
    typeIn(list, "Buy rice");
    list.until("Buy rice");
    typeIn(list, "Call Asha tomorrow 5 pm");
    list.until("Call Asha");
    list.until("Tomorrow");
    TEST_CHECK(list.field().value().empty());
    typeIn(list, "   ");
    const std::string made = read(root / "To-do.md");
    TEST_CHECK(made.contains("# To-do\n- [ ] Buy rice\n- [ ] Call Asha @") && made.contains(" 17:00\n"));
    list.staysOnTheCard();
    list.shot("todo");
    list.press("Tick Buy rice");
    while (!read(root / "To-do.md").contains("- [x] Buy rice")) {
      ::usleep(10000);
    }
    typeIn(list, "Third");
    typeIn(list, "Fourth");
    list.until("Fourth");
    // Three fit, open ones first: the ticked one gives way.
    list.untilGone("Buy rice");
    list.clearTicked();
    while (read(root / "To-do.md").contains("Buy rice")) {
      ::usleep(10000);
    }
    TEST_CHECK(read(root / "To-do.md").contains("- [ ] Third\n- [ ] Fourth\n"));
    // Enter pressed twice adds one task; the next one goes after it.
    typeIn(list, "Fifth");
    typeIn(list, "Fifth");
    typeIn(list, "Sixth");
    // The field shows the words before the note has them.
    while (!read(root / "To-do.md").contains("Sixth")) {
      ::usleep(10000);
    }
    TEST_CHECK(read(root / "To-do.md").contains("- [ ] Fourth\n- [ ] Fifth\n- [ ] Sixth\n"));
    list.staysOnTheCard();
  }
  // The last card gone, nothing watches the folder.
  TEST_CHECK(!notes.running());
  fs::remove_all(root);
  std::println("notes_card_test: ok");
  return 0;
}
