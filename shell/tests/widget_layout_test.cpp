#include "config/atomic_file.h"
#include "config/config_migrations.h"
#include "config/config_service.h"
#include "widgets/desktop_widget_form.h"
#include "core/deferred_call.h"
#include "protocols/async_file_writer.h"
#include "protocols/toml.h"
#include "shell/desktop/widget_layout.h"
#include "tests/async_file_wait.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <print>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#define SEED_CHECK(expression)                                                                                         \
  do {                                                                                                                 \
    if (!(expression)) {                                                                                               \
      std::println(stderr, "seed: {}", seed);                                                                          \
      ::noctalia::test::failCheck(#expression);                                                                        \
    }                                                                                                                  \
  } while (false)

namespace {

  using desktop_widgets::extentOf;
  using desktop_widgets::GridPlace;
  using desktop_widgets::GridSpan;
  using desktop_widgets::LayoutScreen;
  using desktop_widgets::PlacedWidget;
  using desktop_widgets::WidgetBox;
  using desktop_widgets::WidgetExtent;
  using desktop_widgets::WidgetLayout;
  using desktop_widgets::WidgetPlace;
  using desktop_widgets::WidgetSize;

  constexpr std::int32_t kVersion = kDesktopWidgetsSchemaVersion;

  LayoutScreen makeScreen(const std::string& key, float width, float height, float scale = 1.0F, float bar = 32.0F) {
    return {key, width, height, 0.0F, bar, desktop_widgets::gridFor(width, height - bar, 24.0F * scale, scale)};
  }

  GridWidgetState oldWidget(
      const std::string& id, const std::string& output, float cx, float cy, float boxWidth = 0.0F,
      float boxHeight = 0.0F, float screenWidth = 0.0F, float screenHeight = 0.0F
  ) {
    GridWidgetState widget;
    widget.id = id;
    widget.outputName = output;
    widget.spot = OldPlace{cx, cy, screenWidth, screenHeight, boxWidth, boxHeight};
    return widget;
  }

  GridWidgetState gridWidget(
      const std::string& id, const std::string& output, GridSpan size, GridPlace place,
      std::optional<GridPlace> home = std::nullopt
  ) {
    GridWidgetState widget;
    widget.id = id;
    widget.outputName = output;
    widget.spot = GridSpot{size, place, home};
    return widget;
  }

  const FreeSpot& spotOf(const WidgetLayout& layout, std::string_view id) {
    const auto it = std::ranges::find(layout.widgets(), id, &GridWidgetState::id);
    TEST_CHECK(it != layout.widgets().end());
    const auto* spot = std::get_if<FreeSpot>(&it->spot);
    TEST_CHECK(spot != nullptr);
    return *spot;
  }

  // In a form of an older version.
  bool isOld(const GridWidgetState& widget) { return !std::holds_alternative<FreeSpot>(widget.spot); }

  bool sameShown(const std::vector<PlacedWidget>& a, const std::vector<PlacedWidget>& b) {
    return std::ranges::equal(a, b, [](const PlacedWidget& x, const PlacedWidget& y) {
      return x.widget == y.widget
          && x.screen == y.screen
          && x.box == y.box;
    });
  }

  WidgetBox boxOfShown(const WidgetLayout& layout, std::string_view id) {
    const std::vector<PlacedWidget> shown = layout.shown();
    const auto it = std::ranges::find(shown, id, [](const PlacedWidget& placed) { return placed.widget.id; });
    TEST_CHECK(it != shown.end());
    return it->box;
  }

  std::pair<float, float> middleOf(const WidgetBox& box) {
    return {box.x + box.width * 0.5F, box.y + box.height * 0.5F};
  }

  bool near(const std::pair<float, float>& a, const std::pair<float, float>& b) {
    return std::abs(a.first - b.first) < 0.01F && std::abs(a.second - b.second) < 0.01F;
  }

  bool near(const WidgetBox& a, const WidgetBox& b) {
    return near({a.x, a.y}, std::pair{b.x, b.y}) && near({a.width, a.height}, std::pair{b.width, b.height});
  }

  // The saved form through real TOML text, as the overrides file holds it.
  std::vector<GridWidgetState> throughDisk(const std::vector<GridWidgetState>& widgets) {
    toml::array saved;
    for (const GridWidgetState& widget : widgets) {
      toml::table table;
      widgets::writeDesktopSpot(table, widget.spot);
      saved.push_back(std::move(table));
    }
    toml::table root;
    root.insert_or_assign("widget", std::move(saved));
    std::stringstream text;
    text << root;
    const toml::table parsed = toml::parse(text.str());

    std::vector<GridWidgetState> out = widgets;
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[i].spot = widgets::readDesktopSpot(*(*parsed["widget"].as_array())[i].as_table(), "test");
    }
    return out;
  }

  // The middle of every widget is on its screen, so there is always a part of it to take.
  void checkScreenBounds(const WidgetLayout& layout, const std::vector<LayoutScreen>& screens, unsigned seed) {
    const std::vector<PlacedWidget> shown = layout.shown();
    for (const PlacedWidget& placed : shown) {
      const auto screen = std::ranges::find(screens, placed.screen, &LayoutScreen::key);
      SEED_CHECK(screen != screens.end());
      SEED_CHECK(std::isfinite(placed.box.width) && placed.box.width > 0.0F);
      SEED_CHECK(std::isfinite(placed.box.height) && placed.box.height > 0.0F);
      const auto [x, y] = middleOf(placed.box);
      SEED_CHECK(x >= -0.01F && x <= screen->width + 0.01F);
      SEED_CHECK(y >= -0.01F && y <= screen->height + 0.01F);
    }
  }

  // --- The model: random events against a simulated disk. ---

  struct Expected {
    std::string type;
    bool enabled = true;
    std::unordered_map<std::string, WidgetSettingValue> settings;

    bool operator==(const Expected&) const = default;
  };

  std::int64_t markerOf(const GridWidgetState& widget) { return std::get<std::int64_t>(widget.settings.at("marker")); }

  // A clock here is as wide as its size and half as high. One without a size takes it from its box, as the desktop does.
  std::optional<WidgetExtent> ownSize(GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& box) {
    if (widget.type != "clock") {
      return std::nullopt;
    }
    const float taken = box.width > 0.0F ? std::clamp(box.width / screen.grid.scale, 40.0F, 1600.0F) : 212.0F;
    widget.settings.try_emplace("size", static_cast<double>(taken));
    const auto size = static_cast<float>(std::get<double>(widget.settings.at("size")));
    return WidgetExtent{size, size * 0.5F};
  }

  void fitOwnSize(GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& box) {
    const float size = std::min(box.width, box.height * 2.0F) / screen.grid.scale;
    widget.settings.insert_or_assign("size", static_cast<double>(std::clamp(size, 40.0F, 1600.0F)));
  }

  class Model {
  public:
    explicit Model(unsigned startSeed) : seed(startSeed), m_random(startSeed) {}

    void run() {
      load();
      addScreen();
      check();
      for (int step = 0; step < 30; ++step) {
        switch (roll(0, 11)) {
        case 0:
          if (roll(0, 4) == 0) {
            load();
          }
          break;
        case 1:
          addScreen();
          break;
        case 2:
          removeScreen();
          break;
        case 3:
          resizeScreen();
          break;
        case 4:
          move();
          break;
        case 5:
          resize();
          break;
        case 6:
          add();
          break;
        case 7:
          remove();
          break;
        case 8:
          save();
          break;
        case 9:
          break; // a failed save leaves the disk as it was
        case 10:
          restart();
          break;
        default:
          update();
          break;
        }
        check();
      }
    }

  private:
    int roll(int low, int high) { return std::uniform_int_distribution<int>(low, high)(m_random); }

    float randomNumber() {
      switch (roll(0, 9)) {
      case 0:
        return -1.0e30F;
      case 1:
        return 1.0e30F;
      case 2:
        return 0.0F;
      case 3:
        return static_cast<float>(roll(-4000, 0));
      default:
        return static_cast<float>(roll(0, 4000));
      }
    }

    std::string randomScreenName() {
      static const std::vector<std::string> names{"DP-1", "DP-2", "eDP-1", "", "gone"};
      return names[static_cast<std::size_t>(roll(0, 4))];
    }

    int randomIndex() {
      switch (roll(0, 9)) {
      case 0:
        return std::numeric_limits<int>::min();
      case 1:
        return std::numeric_limits<int>::max();
      default:
        return roll(-2, 14);
      }
    }

    GridPlace randomPlace() {
      const int column = randomIndex();
      const int row = randomIndex();
      return {column, row, randomIndex()};
    }

    WidgetSize randomSize() { return static_cast<WidgetSize>(roll(0, 3)); }

    GridWidgetState randomWidget() {
      static const std::vector<std::string> ids{"", "a", "a", "desktop-widget-0000000000000003", "b", "c", "d", "e"};
      std::string id = ids[static_cast<std::size_t>(roll(0, static_cast<int>(ids.size()) - 1))];
      GridWidgetState widget = roll(0, 1) == 0 ? oldWidget(
                                                     id, randomScreenName(), randomNumber(), randomNumber(),
                                                     randomNumber(), randomNumber(), randomNumber(), randomNumber()
                                                 )
                                               : gridWidget(
                                                     id, randomScreenName(), randomSize(), randomPlace(),
                                                     roll(0, 2) == 0 ? std::optional{randomPlace()} : std::nullopt
                                                 );
      if (roll(0, 2) == 0) {
        widget.spot = FreeSpot{randomNumber(), randomNumber(), randomNumber(), randomNumber()};
      }
      widget.type = roll(0, 1) == 0 ? "clock" : "author/plugin:thing";
      widget.enabled = roll(0, 3) != 0;
      const std::int64_t marker = m_nextMarker++;
      widget.settings.emplace("marker", marker);
      widget.settings.emplace("text", std::string("value ") + std::to_string(roll(0, 9)));
      return widget;
    }

    // Without the size, which a resize changes.
    static Expected expectedOf(const GridWidgetState& widget) {
      Expected expected{widget.type, widget.enabled, widget.settings};
      expected.settings.erase("size");
      return expected;
    }

    LayoutScreen randomScreen(const std::string& key) {
      static constexpr float kScales[] = {1.0F, 1.25F, 1.5F, 2.0F};
      const auto width = static_cast<float>(roll(400, 2600));
      const auto height = static_cast<float>(roll(440, 1500));
      return makeScreen(key, width, height, kScales[roll(0, 3)]);
    }

    void setScreens() { m_layout->setScreens(m_screens); }

    void load() {
      std::vector<GridWidgetState> widgets;
      const int count = roll(0, 12);
      m_expected.clear();
      for (int i = 0; i < count; ++i) {
        widgets.push_back(randomWidget());
        m_expected.emplace(markerOf(widgets.back()), expectedOf(widgets.back()));
      }
      // A layout only ever loads what the parser read from a file.
      widgets = throughDisk(widgets);
      m_disk = widgets;
      m_layout = std::make_unique<WidgetLayout>();
      m_layout->setOwnSize(ownSize, fitOwnSize);
      m_layout->load(std::move(widgets), kVersion);
      setScreens();
      m_converted.clear();
    }

    void addScreen() {
      static const std::vector<std::string> names{"DP-1", "DP-2", "eDP-1"};
      const std::string& name = names[static_cast<std::size_t>(roll(0, 2))];
      if (std::ranges::contains(m_screens, name, &LayoutScreen::key)) {
        return;
      }
      m_screens.push_back(randomScreen(name));
      setScreens();
    }

    void removeScreen() {
      if (m_screens.empty()) {
        return;
      }
      m_screens.erase(m_screens.begin() + roll(0, static_cast<int>(m_screens.size()) - 1));
      setScreens();
    }

    void resizeScreen() {
      if (m_screens.empty()) {
        return;
      }
      auto& screen = m_screens[static_cast<std::size_t>(roll(0, static_cast<int>(m_screens.size()) - 1))];
      screen = randomScreen(screen.key);
      setScreens();
    }

    std::string randomId() {
      const auto& widgets = m_layout->widgets();
      if (widgets.empty() || roll(0, 9) == 0) {
        return "missing";
      }
      return widgets[static_cast<std::size_t>(roll(0, static_cast<int>(widgets.size()) - 1))].id;
    }

    std::string randomPresentScreen() {
      if (m_screens.empty() || roll(0, 9) == 0) {
        return "gone";
      }
      return m_screens[static_cast<std::size_t>(roll(0, static_cast<int>(m_screens.size()) - 1))].key;
    }

    void move() {
      const std::string id = randomId();
      const std::string screen = randomPresentScreen();
      const std::vector<GridWidgetState> before = m_layout->widgets();
      const float x = randomNumber();
      const float y = randomNumber();
      const auto preview = m_layout->previewMove(id, screen, x, y);
      if (!m_layout->move(id, screen, x, y)) {
        SEED_CHECK(m_layout->widgets() == before);
        return;
      }
      const auto it = std::ranges::find(m_layout->widgets(), id, &GridWidgetState::id);
      SEED_CHECK(it->outputName == screen);
      checkOnlyChanged(before, id);
      SEED_CHECK(preview && preview->screen == screen && preview->box == boxOfShown(*m_layout, id));
    }

    void resize() {
      const std::string id = randomId();
      const WidgetBox box{randomNumber(), randomNumber(), randomNumber(), randomNumber()};
      const std::vector<GridWidgetState> before = m_layout->widgets();
      const auto preview = m_layout->previewResize(id, box);
      if (!m_layout->resize(id, box)) {
        SEED_CHECK(m_layout->widgets() == before);
        return;
      }
      checkOnlyChanged(before, id);
      SEED_CHECK(preview && preview->box == boxOfShown(*m_layout, id));
    }

    // No other widget gives way, and it lies over them all.
    void checkOnlyChanged(std::vector<GridWidgetState> before, const std::string& id) {
      std::vector<GridWidgetState> now = m_layout->widgets();
      SEED_CHECK(now.size() == before.size() && now.back().id == id);
      now.pop_back();
      std::erase_if(before, [&id](const GridWidgetState& widget) { return widget.id == id; });
      SEED_CHECK(now == before);
    }

    void add() {
      GridWidgetState widget = randomWidget();
      const std::int64_t marker = markerOf(widget);
      const Expected expected = expectedOf(widget);
      const std::string screen = randomPresentScreen();
      const float x = randomNumber();
      const float y = randomNumber();
      const std::vector<GridWidgetState> before = m_layout->widgets();
      const WidgetExtent size{randomNumber(), randomNumber()};
      const bool added = m_layout->add(std::move(widget), screen, size, x, y);
      SEED_CHECK(added == (m_layout->screenFor(screen) != nullptr));
      if (added) {
        m_expected.emplace(marker, expected);
      } else {
        SEED_CHECK(m_layout->widgets() == before);
      }
    }

    void remove() {
      const std::string id = randomId();
      const auto it = std::ranges::find(m_layout->widgets(), id, &GridWidgetState::id);
      if (it == m_layout->widgets().end()) {
        SEED_CHECK(!m_layout->remove(id));
        return;
      }
      const std::int64_t marker = markerOf(*it);
      SEED_CHECK(m_layout->remove(id));
      m_expected.erase(marker);
      m_converted.erase(marker);
    }

    void update() {
      const std::string id = randomId();
      const auto it = std::ranges::find(m_layout->widgets(), id, &GridWidgetState::id);
      if (it == m_layout->widgets().end()) {
        return;
      }
      auto settings = it->settings;
      settings.insert_or_assign("text", std::string("changed ") + std::to_string(roll(0, 9)));
      const std::int64_t marker = markerOf(*it);
      const std::string type = roll(0, 4) == 0 ? (it->type == "clock" ? "weather" : "clock") : it->type;
      const bool enabled = !it->enabled;
      SEED_CHECK(m_layout->update(id, type, enabled, settings));
      settings.erase("size");
      m_expected[marker] = {type, enabled, settings};
    }

    void save() { m_disk = throughDisk(m_layout->widgets()); }

    void restart() {
      m_layout = std::make_unique<WidgetLayout>();
      m_layout->setOwnSize(ownSize, fitOwnSize);
      m_layout->load(m_disk, kVersion);
      setScreens();
      m_expected.clear();
      for (const GridWidgetState& widget : m_disk) {
        m_expected.emplace(markerOf(widget), expectedOf(widget));
      }
      m_converted.clear();
      // What was on disk in the free form is never read back as an older one.
      for (const GridWidgetState& widget : m_disk) {
        if (!isOld(widget)) {
          m_converted.insert(markerOf(widget));
        }
      }
    }

    void check() {
      const auto& widgets = m_layout->widgets();
      std::map<std::int64_t, Expected> found;
      std::set<std::string> ids;
      for (const GridWidgetState& widget : widgets) {
        SEED_CHECK(!widget.id.empty() && ids.insert(widget.id).second);
        SEED_CHECK(found.emplace(markerOf(widget), expectedOf(widget)).second);
        if (!isOld(widget)) {
          m_converted.insert(markerOf(widget));
        } else {
          SEED_CHECK(!m_converted.contains(markerOf(widget)));
        }
      }
      SEED_CHECK(found == m_expected);

      checkScreenBounds(*m_layout, m_screens, seed);

      std::set<std::string> shownIds;
      for (const PlacedWidget& placed : m_layout->shown()) {
        SEED_CHECK(shownIds.insert(placed.widget.id).second);
      }
      for (const GridWidgetState& widget : widgets) {
        const bool present = widget.outputName.empty()
            ? !m_screens.empty()
            : std::ranges::contains(m_screens, widget.outputName, &LayoutScreen::key);
        if (!present) {
          SEED_CHECK(!shownIds.contains(widget.id));
          continue;
        }
        // Every widget of a screen that is there shows on it.
        SEED_CHECK(!isOld(widget) && shownIds.contains(widget.id));
      }

      const std::vector<GridWidgetState> before = widgets;
      const std::vector<PlacedWidget> shown = m_layout->shown();
      setScreens();
      SEED_CHECK(m_layout->widgets() == before);

      WidgetLayout restarted;
      restarted.setOwnSize(ownSize, fitOwnSize);
      restarted.load(throughDisk(before), kVersion);
      restarted.setScreens(m_screens);
      SEED_CHECK(restarted.widgets() == before);
      SEED_CHECK(sameShown(restarted.shown(), shown));
    }

    unsigned seed;
    std::mt19937 m_random;
    std::unique_ptr<WidgetLayout> m_layout;
    std::vector<LayoutScreen> m_screens;
    std::vector<GridWidgetState> m_disk;
    std::map<std::int64_t, Expected> m_expected;
    std::set<std::int64_t> m_converted;
    std::int64_t m_nextMarker = 0;
  };

  // --- One case per line of "Breaks it" that the model alone decides. ---

  // A clock's settings give its size, so its saved spot holds none.
  void checkOwnSize() {
    const LayoutScreen screen = makeScreen("DP-1", 1920.0F, 1080.0F);
    GridWidgetState old = oldWidget("clock", "DP-1", 960.0F, 200.0F, 500.0F, 200.0F);
    old.type = "clock";
    GridWidgetState card = gridWidget("card", "DP-1", WidgetSize::Medium, {0, 3, 0});
    card.type = "weather";

    WidgetLayout layout;
    layout.setOwnSize(ownSize, fitOwnSize);
    layout.load({old, card}, kVersion);
    layout.setScreens({screen});
    TEST_CHECK(layout.hasOwnSize("clock") && !layout.hasOwnSize("card"));
    TEST_CHECK(std::get<double>(layout.widgets().front().settings.at("size")) == 500.0);
    TEST_CHECK(near(boxOfShown(layout, "clock"), {710.0F, 75.0F, 500.0F, 250.0F}));

    // Settings can be tried before they are taken, and it grows about its middle.
    auto settings = layout.widgets().front().settings;
    settings.insert_or_assign("size", 800.0);
    const WidgetBox larger{560.0F, 0.0F, 800.0F, 400.0F};
    TEST_CHECK(near(layout.previewSettings("clock", settings).value().box, larger));
    TEST_CHECK(boxOfShown(layout, "clock").width == 500.0F);
    TEST_CHECK(!layout.previewSettings("gone", {}).has_value());
    TEST_CHECK(layout.update("clock", "clock", true, settings));
    TEST_CHECK(near(boxOfShown(layout, "clock"), larger));

    // Resized, it keeps its shape and its top left, and the new size is a setting.
    TEST_CHECK(layout.resize("clock", {560.0F, 0.0F, 300.0F, 900.0F}));
    TEST_CHECK(near(boxOfShown(layout, "clock"), {560.0F, 0.0F, 300.0F, 150.0F}));
    TEST_CHECK(std::get<double>(layout.widgets().back().settings.at("size")) == 300.0);
    TEST_CHECK(spotOf(layout, "clock").width == 0.0F);

    // No longer a clock: it keeps the box it had.
    const WidgetBox was = boxOfShown(layout, "clock");
    TEST_CHECK(layout.update("clock", "weather", true, {}));
    TEST_CHECK(!layout.hasOwnSize("clock") && near(boxOfShown(layout, "clock"), was));
  }

  void checkFreePlaceAndSize() {
    const LayoutScreen screen = makeScreen("DP-1", 1920.0F, 1080.0F);
    GridWidgetState card = gridWidget("card", "DP-1", WidgetSize::Medium, {0, 1, 0});
    card.type = "weather";
    WidgetLayout layout;
    layout.setOwnSize(ownSize, fitOwnSize);
    layout.load({card}, kVersion);
    layout.setScreens({screen});
    // To the pixel, and partly off the screen too: only the middle stays on it.
    for (const auto& [x, y] : {std::pair{701.0F, 333.0F}, {702.0F, 333.0F}, {0.0F, 1080.0F}}) {
      TEST_CHECK(layout.move("card", "DP-1", x, y));
      TEST_CHECK(near(middleOf(boxOfShown(layout, "card")), {x, y}));
    }
    TEST_CHECK(!layout.move("card", "DP-1", 0.0F, 1080.0F));

    // Any size, of any shape.
    const WidgetBox wanted{300.0F, 200.0F, 517.0F, 123.0F};
    TEST_CHECK(near(layout.previewResize("card", wanted).value().box, wanted));
    TEST_CHECK(layout.resize("card", wanted));
    TEST_CHECK(near(boxOfShown(layout, "card"), wanted));
    WidgetLayout restarted;
    restarted.setOwnSize(ownSize, fitOwnSize);
    restarted.load(throughDisk(layout.widgets()), kVersion);
    restarted.setScreens({screen});
    TEST_CHECK(restarted.widgets() == layout.widgets());
    TEST_CHECK(boxOfShown(restarted, "card") == boxOfShown(layout, "card"));
  }

  void checkConversion() {
    const LayoutScreen screen = makeScreen("DP-1", 1920.0F, 1080.0F);
    WidgetLayout layout;
    layout.load(
        {
            oldWidget("unsized", "DP-1", 100.0F, 100.0F),
            oldWidget("wide", "DP-1", 960.0F, 540.0F, 340.0F, 150.0F),
            // Stored on a half-size screen: the centre scales to the bottom right.
            oldWidget("scaled", "DP-1", 900.0F, 500.0F, 300.0F, 300.0F, 960.0F, 540.0F),
            oldWidget("same-spot", "DP-1", 100.0F, 100.0F),
            oldWidget("away", "HDMI-A-1", 50.0F, 60.0F, 10.0F, 20.0F, 30.0F, 40.0F),
        },
        2
    );
    TEST_CHECK(layout.shown().empty());
    TEST_CHECK(std::ranges::all_of(layout.widgets(), isOld));
    layout.setScreens({screen});

    const WidgetExtent small = extentOf(WidgetSize::Small);
    TEST_CHECK(near(middleOf(boxOfShown(layout, "unsized")), {100.0F, 100.0F}));
    TEST_CHECK(boxOfShown(layout, "unsized").width == small.width);
    TEST_CHECK(near(middleOf(boxOfShown(layout, "wide")), {960.0F, 540.0F}));
    TEST_CHECK(boxOfShown(layout, "wide").width == 340.0F && boxOfShown(layout, "wide").height == 150.0F);
    TEST_CHECK(near(middleOf(boxOfShown(layout, "scaled")), {1800.0F, 1000.0F}));
    TEST_CHECK(boxOfShown(layout, "same-spot") == boxOfShown(layout, "unsized"));
    const GridWidgetState untouched = oldWidget("away", "HDMI-A-1", 50.0F, 60.0F, 10.0F, 20.0F, 30.0F, 40.0F);
    TEST_CHECK(layout.widgets()[4] == untouched);
    TEST_CHECK(layout.shown().size() == 4);

    layout.setScreens({screen, makeScreen("HDMI-A-1", 1280.0F, 720.0F)});
    TEST_CHECK(layout.shown().size() == 5);
    TEST_CHECK(!isOld(layout.widgets()[4]));

    // One from the grid stays where its cells were; one that had to give way returns to its home.
    WidgetLayout cells;
    cells.load(
        {
            gridWidget("there", "DP-1", WidgetSize::Medium, {3, 2, 0}),
            gridWidget("moved", "DP-1", WidgetSize::Small, {0, 0, 0}, GridPlace{5, 1, 0}),
        },
        3
    );
    cells.setScreens({screen});
    const auto was = [&screen](GridSpan size, GridPlace place) {
      WidgetBox box = desktop_widgets::boxOf(screen.grid, place, size);
      box.x += screen.usableX;
      box.y += screen.usableY;
      return box;
    };
    TEST_CHECK(near(boxOfShown(cells, "there"), was(WidgetSize::Medium, {3, 2, 0})));
    TEST_CHECK(near(boxOfShown(cells, "moved"), was(WidgetSize::Small, {5, 1, 0})));
  }

  void checkScreenGoneOrRenamed() {
    WidgetLayout layout;
    layout.load({gridWidget("a", "DP-1", WidgetSize::Small, {3, 1, 0})}, kVersion);
    const LayoutScreen screen = makeScreen("DP-1", 1920.0F, 1080.0F);
    layout.setScreens({screen});
    const auto before = layout.widgets();
    layout.setScreens({});
    TEST_CHECK(layout.shown().empty() && layout.widgets() == before);
    layout.setScreens({makeScreen("DP-9", 1920.0F, 1080.0F)});
    TEST_CHECK(layout.shown().empty() && layout.widgets() == before);
    TEST_CHECK(!layout.move("a", "DP-1", 10.0F, 10.0F));
    TEST_CHECK(!layout.resize("a", {0.0F, 0.0F, 300.0F, 300.0F}));
    layout.setScreens({screen});
    TEST_CHECK(layout.shown().size() == 1 && layout.widgets() == before);

    // An empty output name takes the first screen and keeps it.
    layout.load({gridWidget("b", "", WidgetSize::Small, {0, 0, 0})}, kVersion);
    TEST_CHECK(layout.widgets()[0].outputName == "DP-1");
  }

  void checkScaleAndSmallGrid() {
    WidgetLayout layout;
    layout.load(
        {
            gridWidget("a", "DP-1", WidgetSize::Large, {0, 0, 0}),
            gridWidget("b", "DP-1", WidgetSize::Medium, {4, 0, 0}),
            gridWidget("c", "DP-1", WidgetSize::Small, {8, 3, 0}),
        },
        kVersion
    );
    const LayoutScreen full = makeScreen("DP-1", 1920.0F, 1080.0F);
    const LayoutScreen scaled = makeScreen("DP-1", 1920.0F, 1080.0F, 2.0F);
    const LayoutScreen one = makeScreen("DP-1", 420.0F, 460.0F, 2.0F);
    layout.setScreens({full});
    const auto original = layout.widgets();
    layout.setScreens({scaled});
    checkScreenBounds(layout, {scaled}, 0);
    TEST_CHECK(layout.widgets() == original);
    TEST_CHECK(boxOfShown(layout, "c").width == 2.0F * extentOf(WidgetSize::Small).width);
    // All three stay on a screen hardly larger than one of them.
    layout.setScreens({one});
    TEST_CHECK(layout.shown().size() == 3);
    checkScreenBounds(layout, {one}, 0);
    layout.setScreens({full});
    TEST_CHECK(layout.widgets() == original);

    // One too large for this screen is drawn smaller on it, and keeps its size for the next.
    WidgetLayout small;
    small.load({gridWidget("big", "DP-1", WidgetSize::Large, {0, 0, 0})}, kVersion);
    small.setScreens({full});
    TEST_CHECK(small.resize("big", {0.0F, 0.0F, 1900.0F, 1000.0F}));
    small.setScreens({one});
    TEST_CHECK(boxOfShown(small, "big").width < 1900.0F);
    small.setScreens({full});
    TEST_CHECK(boxOfShown(small, "big").width == 1900.0F);
  }

  void checkHostileNumbers() {
    constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
    constexpr float kInfinity = std::numeric_limits<float>::infinity();
    constexpr float kHuge = std::numeric_limits<float>::max();
    constexpr int kMax = std::numeric_limits<int>::max();
    constexpr int kMin = std::numeric_limits<int>::min();
    WidgetLayout layout;
    layout.load(
        {
            oldWidget("nan", "DP-1", kNan, kNan, kNan, kNan, kNan, kNan),
            oldWidget("inf", "DP-1", kInfinity, -kInfinity, kInfinity, kInfinity, kInfinity, kInfinity),
            oldWidget("huge", "DP-1", kHuge, kHuge, kHuge, kHuge, 1.0e-30F, 1.0e-30F),
            oldWidget("negative", "DP-1", -50.0F, -50.0F, -5.0F, -5.0F, -10.0F, -10.0F),
            gridWidget("far", "DP-1", WidgetSize::Mini, {kMax, kMax, kMax}, GridPlace{kMin, kMin, kMin}),
            gridWidget("low", "DP-1", WidgetSize::Large, {kMin, kMin, kMin}),
        },
        2
    );
    const LayoutScreen screen = makeScreen("DP-1", 1920.0F, 1080.0F);
    layout.setScreens({screen});
    checkScreenBounds(layout, {screen}, 0);
    TEST_CHECK(layout.shown().size() == 6);
    TEST_CHECK(layout.move("negative", "DP-1", kNan, kInfinity));
    (void)layout.resize("nan", {kNan, kInfinity, kNan, kInfinity});
    (void)layout.resize("huge", {-kHuge, kHuge, kHuge, -kHuge});
    checkScreenBounds(layout, {screen}, 0);

    const toml::table hostile = toml::parse("x = nan\ny = 7.5\nwidth = -3.0\nheight = 1e300\n");
    const auto free = std::get<FreeSpot>(widgets::readDesktopSpot(hostile, "test"));
    TEST_CHECK(free.x == 0.5F && free.y == 1.0F && free.width == 0.0F && free.height == 0.0F);

    const toml::table parsed = toml::parse(
        "size = 'large'\ncolumn = 9223372036854775807\nrow = -9223372036854775808\n"
        "[old]\ncx = nan\ncy = inf\nbox_width = -4.0\nplacement_width = 1e300\n"
    );
    const auto spot = widgets::readDesktopSpot(parsed, "test");
    TEST_CHECK(std::get<GridSpot>(spot).place.column == kMax);
    TEST_CHECK(std::get<GridSpot>(spot).place.row == kMin);
    const auto old = std::get<OldPlace>(widgets::readDesktopSpot(*parsed["old"].as_table(), "test"));
    TEST_CHECK(old.cx == 0.0F && old.cy == 0.0F && old.boxWidth == 0.0F);
  }

  void checkIds() {
    WidgetLayout layout;
    layout.load(
        {
            oldWidget("", "DP-1", 0.0F, 0.0F),
            oldWidget("", "DP-1", 0.0F, 0.0F),
            oldWidget("desktop-widget-0000000000000007", "DP-1", 0.0F, 0.0F),
            oldWidget("desktop-widget-0000000000000007", "DP-1", 0.0F, 0.0F),
        },
        2
    );
    std::set<std::string> ids;
    for (const GridWidgetState& widget : layout.widgets()) {
      ids.insert(widget.id);
    }
    TEST_CHECK(ids.size() == 4 && !ids.contains(""));
    TEST_CHECK(layout.widgets()[2].id == "desktop-widget-0000000000000007");

    layout.setScreens({makeScreen("DP-1", 1920.0F, 1080.0F)});
    TEST_CHECK(
        layout.add(oldWidget(layout.widgets()[2].id, "", 0, 0), "DP-1", extentOf(WidgetSize::Small), 0.0F, 0.0F)
    );
    ids.clear();
    for (const GridWidgetState& widget : layout.widgets()) {
      ids.insert(widget.id);
    }
    TEST_CHECK(ids.size() == 5);
  }

  void checkUnknownSize() {
    const toml::table parsed = toml::parse("size = 'enormous'\ncolumn = 2\nrow = 1\n");
    const auto spot = std::get<GridSpot>(widgets::readDesktopSpot(parsed, "test"));
    TEST_CHECK(spot.size == WidgetSize::Small);
    TEST_CHECK((spot.place == GridPlace{2, 1, 0}));
  }

  void checkNewerVersion() {
    WidgetLayout layout;
    layout.load({gridWidget("a", "DP-1", WidgetSize::Small, {1, 1, 0})}, kVersion + 1);
    layout.setScreens({makeScreen("DP-1", 1920.0F, 1080.0F)});
    TEST_CHECK(layout.readOnly() && layout.shown().size() == 1);
    TEST_CHECK(!layout.move("a", "DP-1", 0.0F, 0.0F));
    TEST_CHECK(!layout.resize("a", {0.0F, 0.0F, 300.0F, 300.0F}));
    TEST_CHECK(!layout.add(oldWidget("b", "", 0, 0), "DP-1", extentOf(WidgetSize::Small), 0.0F, 0.0F));
    TEST_CHECK(!layout.remove("a"));
    TEST_CHECK(!layout.update("a", "clock", false, {}));
  }

  void checkTwoScreensOneName() {
    WidgetLayout layout;
    layout.load({gridWidget("a", "Acme Panel", WidgetSize::Small, {0, 0, 0})}, kVersion);
    const auto ambiguous = [](std::string_view) -> std::optional<std::string> { return std::nullopt; };
    const LayoutScreen screen = makeScreen("DP-1", 1920.0F, 1080.0F);
    const auto before = layout.widgets();
    layout.setScreens({screen, makeScreen("DP-2", 1920.0F, 1080.0F)}, ambiguous);
    TEST_CHECK(layout.shown().empty() && layout.widgets() == before);

    // Two screens under one key: the first one counts, nothing is shown twice.
    layout.load({gridWidget("a", "DP-1", WidgetSize::Small, {0, 0, 0})}, kVersion);
    layout.setScreens({screen, makeScreen("DP-1", 800.0F, 600.0F)}, {});
    TEST_CHECK(layout.shown().size() == 1);
    TEST_CHECK(layout.screenFor("DP-1")->width == 1920.0F);
  }

  // No widget is ever in the way of another: they lie over each other where the user puts them.
  void checkOverlap() {
    WidgetLayout layout;
    layout.load({gridWidget("a", "DP-1", WidgetSize::Large, {0, 0, 0})}, kVersion);
    layout.setScreens({makeScreen("DP-1", 1920.0F, 1080.0F)});
    const WidgetBox under = boxOfShown(layout, "a");
    TEST_CHECK(layout.add(
        oldWidget("b", "", 0, 0), "DP-1", extentOf(WidgetSize::Small), middleOf(under).first, middleOf(under).second
    ));
    TEST_CHECK(boxOfShown(layout, "a") == under);
    TEST_CHECK(near(middleOf(boxOfShown(layout, "b")), middleOf(under)));
    TEST_CHECK(!layout.add(oldWidget("c", "", 0, 0), "gone", extentOf(WidgetSize::Small), 0.0F, 0.0F));
  }

  void checkApplyPlaces() {
    WidgetLayout layout;
    layout.load(
        {gridWidget("a", "DP-1", WidgetSize::Small, {0, 0, 0}), gridWidget("b", "DP-1", WidgetSize::Small, {3, 0, 0})},
        kVersion
    );
    layout.setScreens({makeScreen("DP-1", 1920.0F, 1080.0F)});
    const auto before = layout.widgets();
    const std::vector<WidgetPlace> unknown{{"a", 500.0F, 500.0F}, {"gone", 1.0F, 1.0F}};
    TEST_CHECK(!layout.applyPlaces("DP-1", unknown) && layout.widgets() == before);
    const std::vector<WidgetPlace> twice{{"a", 500.0F, 500.0F}, {"a", 1.0F, 1.0F}};
    TEST_CHECK(!layout.applyPlaces("DP-1", twice) && layout.widgets() == before);
    const std::vector<WidgetPlace> both{{"a", 500.0F, 500.0F}, {"b", 800.0F, 300.0F}};
    TEST_CHECK(layout.applyPlaces("DP-1", both));
    TEST_CHECK(near(middleOf(boxOfShown(layout, "a")), {500.0F, 500.0F}));
    TEST_CHECK(near(middleOf(boxOfShown(layout, "b")), {800.0F, 300.0F}));
    TEST_CHECK(!layout.applyPlaces("DP-1", both));
  }

  // --- The saved file: the real ConfigService in a temporary home. ---

  constexpr std::string_view kVersion2Overrides = R"([desktop_widgets]
schema_version = 2
widget_order = [ "desktop-widget-0000000000000001", "desktop-widget-0000000000000002" ]

[desktop_widgets.grid]
cell_size = 16
major_interval = 4
visible = true

[desktop_widgets.widget.desktop-widget-0000000000000001]
box_height = 0.0
box_width = 0.0
cx = 200.0
cy = 200.0
output = "DP-1"
placement_height = 1080.0
placement_width = 1920.0
rotation = 0.5
type = "clock"

[desktop_widgets.widget.desktop-widget-0000000000000002]
box_height = 150.0
box_width = 340.0
cx = 900.0
cy = 500.0
flip_x = true
output = "DP-1"
placement_height = 1080.0
placement_width = 1920.0
rotation = 0.0
type = "weather"

[desktop_widgets.widget.desktop-widget-0000000000000002.settings]
background_opacity = 0.5
)";

  std::string readText(const std::filesystem::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  // Waits for the background writer, then runs the completions it posted; twice, since a completion may write again.
  void settleWrites() {
    for (int pass = 0; pass < 2; ++pass) {
      const auto written = std::make_shared<std::promise<void>>();
      andromeda::runFileOpAsync([written] {
        written->set_value();
        return true;
      });
      TEST_CHECK(written->get_future().wait_for(std::chrono::seconds(10)) == std::future_status::ready);
      for (auto& done : DeferredCall::takePending()) {
        done();
      }
    }
  }

  struct Home {
    std::filesystem::path root;
    std::filesystem::path state;
    std::filesystem::path overrides;
    std::filesystem::path copy;
  };

  Home makeHome(const std::filesystem::path& root, std::string_view overrides) {
    removeTree(root);
    const Home home{
        root, root / "state" / "andromeda" / "shell", root / "state" / "andromeda" / "shell" / "overrides.toml",
        root / "state" / "andromeda" / "shell" / "desktop-widgets-v2.toml"
    };
    std::filesystem::create_directories(root / "config" / "andromeda" / "shell");
    std::filesystem::create_directories(home.state);
    std::ofstream(home.overrides)
        << "config_version = "
        << andromeda::config::currentConfigVersion()
        << "\n\n"
        << overrides;
    ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
    ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
    return home;
  }

  DesktopWidgetsConfig converted(const ConfigService& config) {
    DesktopWidgetsConfig next = config.config().features.get<DesktopWidgetsConfig>();
    WidgetLayout layout;
    layout.load(next.widgets, next.schemaVersion);
    layout.setScreens({makeScreen("DP-1", 1920.0F, 1080.0F)});
    next.widgets = layout.widgets();
    next.schemaVersion = kVersion;
    return next;
  }

  bool copyEqualsOriginal(const Home& home) {
    const toml::table original = toml::parse(kVersion2Overrides);
    const toml::table copy = toml::parse(readText(home.copy));
    return *copy["desktop_widgets"].as_table() == *original["desktop_widgets"].as_table();
  }

  int oldKeysOnDisk(const Home& home) {
    const toml::table root = toml::parse(readText(home.overrides));
    int count = 0;
    for (const auto& [id, node] : *root["desktop_widgets"]["widget"].as_table()) {
      for (const std::string_view key : {"cx", "cy", "box_width", "placement_width", "rotation", "flip_x"}) {
        count += node.as_table()->contains(key) ? 1 : 0;
      }
    }
    return count;
  }

  void checkCopyAndSave(const std::filesystem::path& root) {
    const Home home = makeHome(root, kVersion2Overrides);
    DesktopWidgetsConfig first;
    {
      ConfigService config;
      TEST_CHECK(widgets::desktopWidgetsInOverrides(config));
      TEST_CHECK(config.config().features.get<DesktopWidgetsConfig>().widgets.size() == 2);
      TEST_CHECK(
          config.config().features.get<DesktopWidgetsConfig>().widgets.size() == 2 && isOld(config.config().features.get<DesktopWidgetsConfig>().widgets[0])
      );
      first = converted(config);
      TEST_CHECK(widgets::setDesktopWidgetsState(config, first));
      // A second save while the copy is pending: the latest state is the one written.
      DesktopWidgetsConfig second = first;
      second.widgets[0].enabled = false;
      TEST_CHECK(widgets::setDesktopWidgetsState(config, second));
      TEST_CHECK(oldKeysOnDisk(home) > 0);
      settleWrites();
      TEST_CHECK(config.config().features.get<DesktopWidgetsConfig>() == second);
      first = second;
    }
    TEST_CHECK(copyEqualsOriginal(home));
    TEST_CHECK(oldKeysOnDisk(home) == 0);
    const std::string copy = readText(home.copy);
    {
      // Restart: the same layout, and the copy is not written again.
      ConfigService config;
      TEST_CHECK(config.config().features.get<DesktopWidgetsConfig>() == first);
      TEST_CHECK(converted(config) == first);
      DesktopWidgetsConfig third = first;
      third.widgets.pop_back();
      TEST_CHECK(widgets::setDesktopWidgetsState(config, third));
      settleWrites();
    }
    TEST_CHECK(readText(home.copy) == copy);
  }

  void checkCrashBetweenCopyAndSave(const std::filesystem::path& root) {
    const Home home = makeHome(root, kVersion2Overrides);
    const std::string original = readText(home.overrides);
    {
      ConfigService config;
      TEST_CHECK(widgets::setDesktopWidgetsState(config, converted(config)));
      TEST_CHECK(waitFileWritten(home.copy));
      // The process ends before the completion runs: the layout was never saved.
    }
    (void)DeferredCall::takePending();
    TEST_CHECK(readText(home.overrides) == original);
    TEST_CHECK(copyEqualsOriginal(home));
    const std::string copy = readText(home.copy);
    ConfigService config;
    const DesktopWidgetsConfig next = converted(config);
    TEST_CHECK(widgets::setDesktopWidgetsState(config, next));
    settleWrites();
    TEST_CHECK(oldKeysOnDisk(home) == 0);
    TEST_CHECK(readText(home.copy) == copy);
  }

  // A failed write is told to who asked, and the next save writes, also one that changes nothing since.
  void checkFailedSave(const std::filesystem::path& root) {
    TEST_CHECK(::geteuid() != 0);
    const Home home = makeHome(root, kVersion2Overrides);
    const std::string original = readText(home.overrides);
    DirectoryWatcher dirs;
    ConfigService config(&dirs);
    const auto alive = std::make_shared<int>(0);
    int failures = 0;
    config.addSaveFailedCallback(alive, [&] { failures += config.overridesUnwritten() ? 1 : 0; });
    const DesktopWidgetsConfig first = converted(config);

    // The copy of the old layout fails: nothing is written over it, and the next save tries the copy again.
    TEST_CHECK(::chmod(home.state.c_str(), 0500) == 0);
    for (int attempt = 1; attempt <= 2; ++attempt) {
      TEST_CHECK(widgets::setDesktopWidgetsState(config, first));
      settleWrites();
      TEST_CHECK(failures == attempt);
      TEST_CHECK(readText(home.overrides) == original);
      TEST_CHECK(!std::filesystem::exists(home.copy));
    }
    TEST_CHECK(::chmod(home.state.c_str(), 0700) == 0);
    TEST_CHECK(widgets::setDesktopWidgetsState(config, first));
    settleWrites();
    TEST_CHECK(copyEqualsOriginal(home));
    TEST_CHECK(oldKeysOnDisk(home) == 0);
    TEST_CHECK(!config.overridesUnwritten());

    // The layout's own write fails after the save returned.
    DesktopWidgetsConfig second = first;
    second.widgets.pop_back();
    const std::string saved = readText(home.overrides);
    TEST_CHECK(::chmod(home.state.c_str(), 0500) == 0);
    TEST_CHECK(widgets::setDesktopWidgetsState(config, second));
    settleWrites();
    TEST_CHECK(failures == 3);
    TEST_CHECK(readText(home.overrides) == saved);
    TEST_CHECK(::chmod(home.state.c_str(), 0700) == 0);
    TEST_CHECK(widgets::setDesktopWidgetsState(config, second));
    settleWrites();
    TEST_CHECK(readText(home.overrides) != saved);
    TEST_CHECK(toml::parse(readText(home.overrides))["desktop_widgets"]["widget"].as_table()->size()
               == second.widgets.size());
    TEST_CHECK(!config.overridesUnwritten());
  }

  void checkNewerFileIsKept(const std::filesystem::path& root) {
    std::string newer{kVersion2Overrides};
    newer.replace(newer.find("schema_version = 2"), 18, "schema_version = " + std::to_string(kVersion + 1));
    const Home home = makeHome(root, newer);
    const std::string original = readText(home.overrides);
    ConfigService config;
    TEST_CHECK(config.config().features.get<DesktopWidgetsConfig>().schemaVersion == kVersion + 1);
    TEST_CHECK(!widgets::setDesktopWidgetsState(config, converted(config)));
    settleWrites();
    TEST_CHECK(readText(home.overrides) == original);
    TEST_CHECK(!std::filesystem::exists(home.copy));
  }

  // A layout from the grid is copied before the first save in the free form, beside an older copy.
  void checkGridCopy(const std::filesystem::path& root) {
    constexpr std::string_view kGrid = R"([desktop_widgets]
schema_version = 3
widget_order = [ "a" ]

[desktop_widgets.widget.a]
column = 3
output = "DP-1"
row = 1
size = "medium"
type = "weather"
)";
    const Home home = makeHome(root, kGrid);
    std::ofstream(home.copy) << "kept = true\n";
    {
      ConfigService config;
      TEST_CHECK(widgets::setDesktopWidgetsState(config, converted(config)));
      settleWrites();
    }
    const toml::table copy = toml::parse(readText(home.state / "desktop-widgets-v3.toml"));
    TEST_CHECK(*copy["desktop_widgets"].as_table() == *toml::parse(kGrid)["desktop_widgets"].as_table());
    TEST_CHECK(readText(home.copy) == "kept = true\n");
    const toml::table saved = toml::parse(readText(home.overrides));
    const auto widget = saved["desktop_widgets"]["widget"]["a"];
    TEST_CHECK(saved["desktop_widgets"]["schema_version"].value_or(0) == kVersion);
    TEST_CHECK(widget["x"].is_number() && widget["width"].is_number());
    TEST_CHECK(!widget["column"] && !widget["row"] && !widget["size"]);
  }

  // The lock screen's widgets take the same form: a layout in px is copied before the first save, its widgets keep
  // their place and size, and its login box stays in px. The next save makes no copy.
  void checkLockCopy(const std::filesystem::path& root) {
    constexpr std::string_view kLock = R"([lockscreen_widgets]
enabled = true
widget_order = [ "card", "box" ]

[lockscreen_widgets.widget.card]
box_height = 170.0
box_width = 360.0
cx = 480.0
cy = 810.0
output = "DP-1"
placement_height = 1080.0
placement_width = 1920.0
rotation = 0.0
type = "weather"

[lockscreen_widgets.widget.box]
box_width = 400.0
cx = 960.0
cy = 900.0
output = "DP-1"
placement_height = 1080.0
placement_width = 1920.0
type = "login_box"
)";
    const Home home = makeHome(root, kLock);
    const std::filesystem::path copyPath = home.state / "lockscreen-widgets-v2.toml";
    WidgetBox before;
    {
      ConfigService config;
      LockscreenWidgetsConfig next = config.config().features.get<LockscreenWidgetsConfig>();
      TEST_CHECK(next.widgets.size() == 2);
      WidgetLayout layout;
      layout.setScreens({makeScreen("DP-1", 1920.0F, 1080.0F)});
      layout.load({next.widgets[0]}, next.schemaVersion);
      before = layout.shown().front().box;
      TEST_CHECK(before == WidgetBox(300.0F, 725.0F, 360.0F, 170.0F));
      next.widgets[0] = layout.widgets().front();
      TEST_CHECK(widgets::setLockscreenWidgetsState(config, next));
      settleWrites();
      TEST_CHECK(std::filesystem::exists(copyPath));
      const toml::table copy = toml::parse(readText(copyPath));
      TEST_CHECK(*copy["lockscreen_widgets"].as_table() == *toml::parse(kLock)["lockscreen_widgets"].as_table());
      std::filesystem::remove(copyPath);
      next.widgets[0].enabled = false;
      TEST_CHECK(widgets::setLockscreenWidgetsState(config, next));
      settleWrites();
      TEST_CHECK(!std::filesystem::exists(copyPath));
    }
    const toml::table saved = toml::parse(readText(home.overrides));
    const auto section = saved["lockscreen_widgets"];
    TEST_CHECK(section["schema_version"].value_or(0) == kVersion);
    TEST_CHECK(section["widget"]["card"]["x"].is_number() && !section["widget"]["card"]["cx"]);
    TEST_CHECK(section["widget"]["box"]["cx"].value_or(0.0) == 960.0);
    // On a screen of half the size it stands at the same share of it.
    ConfigService config;
    const auto& read = config.config().features.get<LockscreenWidgetsConfig>();
    WidgetLayout small;
    small.setScreens({makeScreen("DP-1", 960.0F, 540.0F)});
    small.load({read.widgets[0]}, read.schemaVersion);
    const WidgetBox box = small.shown().front().box;
    TEST_CHECK(near(std::pair{box.x + box.width * 0.5F, box.y + box.height * 0.5F}, std::pair{240.0F, 405.0F}));
    TEST_CHECK(box.width == before.width);
  }

  // What a newer version wrote about the grid or a widget stays through a save of this one.
  void checkNewerKeysStay(const std::filesystem::path& root) {
    std::string newer{kVersion2Overrides};
    newer.replace(newer.find("schema_version = 2"), 18, "schema_version = " + std::to_string(kVersion));
    newer.replace(newer.find("cell_size = 16"), 14, "cell_size = 16\nsnap = \"half\"");
    newer.replace(newer.find("type = \"clock\""), 14, "type = \"clock\"\npinned = true\nsettings = { later = { a = 1 } }");
    const Home home = makeHome(root, newer);
    {
      ConfigService config;
      DesktopWidgetsConfig next = config.config().features.get<DesktopWidgetsConfig>();
      TEST_CHECK(next.widgets.size() == 2);
      next.widgets[0].enabled = false;
      TEST_CHECK(widgets::setDesktopWidgetsState(config, next));
      settleWrites();
    }
    const toml::table saved = toml::parse(readText(home.overrides));
    const auto section = saved["desktop_widgets"];
    const auto clock = section["widget"]["desktop-widget-0000000000000001"];
    TEST_CHECK(clock["enabled"].value_or(true) == false);
    TEST_CHECK(clock["pinned"].value_or(false));
    TEST_CHECK(clock["settings"]["later"]["a"].value_or(0) == 1);
    TEST_CHECK(section["grid"]["snap"].value_or(std::string()) == "half");
  }

  // Random saves, failures and restarts over the real file: the copy is written once and equals the original.
  void checkFileModel(const std::filesystem::path& root) {
    for (unsigned seed = 1; seed <= 12; ++seed) {
      std::mt19937 random(seed);
      const Home home = makeHome(root, kVersion2Overrides);
      auto config = std::make_unique<ConfigService>();
      std::string copy;
      for (int step = 0; step < 8; ++step) {
        const int event = std::uniform_int_distribution<int>(0, 2)(random);
        if (event == 2) {
          settleWrites();
          config = std::make_unique<ConfigService>();
          continue;
        }
        DesktopWidgetsConfig next = converted(*config);
        SEED_CHECK(next.widgets.size() == 2);
        next.widgets[static_cast<std::size_t>(event)].enabled = step % 2 == 0;
        SEED_CHECK(widgets::setDesktopWidgetsState(*config, next));
        settleWrites();
        SEED_CHECK(config->config().features.get<DesktopWidgetsConfig>() == next);
        SEED_CHECK(oldKeysOnDisk(home) == 0);
        SEED_CHECK(copyEqualsOriginal(home));
        if (copy.empty()) {
          copy = readText(home.copy);
        }
        SEED_CHECK(readText(home.copy) == copy);
      }
    }
  }

  void printConversionCost() {
    std::vector<GridWidgetState> widgets;
    std::mt19937 random(1);
    std::uniform_real_distribution<float> x(0.0F, 3840.0F);
    std::uniform_real_distribution<float> y(0.0F, 2160.0F);
    for (int i = 0; i < 100; ++i) {
      const float cx = x(random);
      const float cy = y(random);
      widgets.push_back(oldWidget(std::to_string(i), "DP-1", cx, cy));
    }
    const LayoutScreen screen = makeScreen("DP-1", 3840.0F, 2160.0F);
    WidgetLayout layout;
    const auto start = std::chrono::steady_clock::now();
    layout.load(widgets, 2);
    layout.setScreens({screen});
    const std::chrono::duration<double, std::milli> spent = std::chrono::steady_clock::now() - start;
    TEST_CHECK(layout.widgets().size() == 100);
    std::println(
        "100 widgets converted in {:.3f} ms ({} shown, {}x{} grid)", spent.count(), layout.shown().size(),
        screen.grid.columns, screen.grid.rows
    );
  }

} // namespace

TEST_MAIN(widget_layout) {
  checkConversion();
  checkScreenGoneOrRenamed();
  checkScaleAndSmallGrid();
  checkHostileNumbers();
  checkIds();
  checkUnknownSize();
  checkNewerVersion();
  checkTwoScreensOneName();
  checkOverlap();
  checkApplyPlaces();
  checkOwnSize();
  checkFreePlaceAndSize();
  for (unsigned seed = 1; seed <= 1500; ++seed) {
    Model(seed).run();
  }
  printConversionCost();

  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("andromeda-widget-layout-" + std::to_string(::getpid()));
  checkCopyAndSave(root);
  checkCrashBetweenCopyAndSave(root);
  checkFailedSave(root);
  checkNewerFileIsKept(root);
  checkGridCopy(root);
  checkLockCopy(root);
  checkNewerKeysStay(root);
  checkFileModel(root);
  removeTree(root);
  return 0;
}
