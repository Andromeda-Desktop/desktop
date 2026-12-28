#include "config/atomic_file.h"
#include "config/config_migrations.h"
#include "config/config_service.h"
#include "widgets/desktop_widget_form.h"
#include "core/deferred_call.h"
#include "protocols/async_file_writer.h"
#include "protocols/toml.h"
#include "shell/desktop/widget_editor_adapter.h"
#include "shell/desktop/widget_layout.h"
#include "tests/async_file_wait.h"
#include "tests/test_check.h"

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

  using desktop_widgets::GridPlace;
  using desktop_widgets::GridSpan;
  using desktop_widgets::LayoutScreen;
  using desktop_widgets::PlacedWidget;
  using desktop_widgets::WidgetLayout;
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
      const std::string& id, const std::string& output, WidgetSize size, GridPlace place,
      std::optional<GridPlace> home = std::nullopt
  ) {
    GridWidgetState widget;
    widget.id = id;
    widget.outputName = output;
    widget.spot = GridSpot{size, place, home};
    return widget;
  }

  const GridSpot& spotOf(const WidgetLayout& layout, std::string_view id) {
    const auto it = std::ranges::find(layout.widgets(), id, &GridWidgetState::id);
    TEST_CHECK(it != layout.widgets().end());
    const auto* spot = std::get_if<GridSpot>(&it->spot);
    TEST_CHECK(spot != nullptr);
    return *spot;
  }

  bool isOld(const GridWidgetState& widget) { return std::holds_alternative<OldPlace>(widget.spot); }

  bool sameShown(const std::vector<PlacedWidget>& a, const std::vector<PlacedWidget>& b) {
    return std::ranges::equal(a, b, [](const PlacedWidget& x, const PlacedWidget& y) {
      return x.widget == y.widget
          && x.screen == y.screen
          && x.size == y.size
          && x.box.x == y.box.x
          && x.box.y == y.box.y
          && x.box.width == y.box.width
          && x.box.height == y.box.height;
    });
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

  void checkScreenBounds(const WidgetLayout& layout, const std::vector<LayoutScreen>& screens, unsigned seed) {
    const std::vector<PlacedWidget> shown = layout.shown();
    for (std::size_t i = 0; i < shown.size(); ++i) {
      const auto screen = std::ranges::find(screens, shown[i].screen, &LayoutScreen::key);
      SEED_CHECK(screen != screens.end());
      const auto& box = shown[i].box;
      const auto& grid = screen->grid;
      const float left = screen->usableX + grid.originX;
      const float top = screen->usableY + grid.originY;
      SEED_CHECK(box.x >= left && box.y >= top);
      SEED_CHECK(box.x + box.width <= left + static_cast<float>(grid.columns * 176 - 16) * grid.scale + 0.01F);
      SEED_CHECK(box.y + box.height <= top + static_cast<float>(grid.rows * 176 - 16) * grid.scale + 0.01F);
      SEED_CHECK(box.x >= 0.0F && box.y >= 0.0F);
      SEED_CHECK(box.x + box.width <= screen->width && box.y + box.height <= screen->height);
      for (std::size_t j = i + 1; j < shown.size(); ++j) {
        if (shown[j].screen != shown[i].screen) {
          continue;
        }
        const auto& other = shown[j].box;
        SEED_CHECK(
            !(box.x < other.x + other.width
              && other.x < box.x + box.width
              && box.y < other.y + other.height
              && other.y < box.y + box.height)
        );
      }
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

  // A clock lies on the grid by its own footprint, here from its text, as its settings decide it.
  std::optional<GridSpan> clockFootprint(
      GridWidgetState& widget, const LayoutScreen& /*screen*/, const desktop_widgets::WidgetBox& /*box*/
  ) {
    if (widget.type != "clock") {
      return std::nullopt;
    }
    const auto it = widget.settings.find("text");
    const std::size_t hash =
        it == widget.settings.end() ? 0 : std::hash<std::string>{}(std::get<std::string>(it->second));
    return GridSpan{1 + static_cast<int>(hash % 6), 1 + static_cast<int>(hash / 6 % 3)};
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
      widget.type = roll(0, 1) == 0 ? "clock" : "author/plugin:thing";
      widget.enabled = roll(0, 3) != 0;
      const std::int64_t marker = m_nextMarker++;
      widget.settings.emplace("marker", marker);
      widget.settings.emplace("text", std::string("value ") + std::to_string(roll(0, 9)));
      return widget;
    }

    static Expected expectedOf(const GridWidgetState& widget) { return {widget.type, widget.enabled, widget.settings}; }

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
      m_layout->setFootprint(clockFootprint);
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
      if (!m_layout->move(id, screen, x, y)) {
        SEED_CHECK(m_layout->widgets() == before);
        return;
      }
      const auto it = std::ranges::find(m_layout->widgets(), id, &GridWidgetState::id);
      SEED_CHECK(it->outputName == screen);
      SEED_CHECK(!std::get<GridSpot>(it->spot).home);
    }

    void resize() {
      const std::string id = randomId();
      const WidgetSize size = randomSize();
      const std::vector<GridWidgetState> before = m_layout->widgets();
      if (!m_layout->resize(id, size)) {
        SEED_CHECK(m_layout->widgets() == before);
        return;
      }
      SEED_CHECK(spotOf(*m_layout, id).size == size && !spotOf(*m_layout, id).home);
    }

    void add() {
      GridWidgetState widget = randomWidget();
      const std::int64_t marker = markerOf(widget);
      const Expected expected = expectedOf(widget);
      const std::string screen = randomPresentScreen();
      const float x = randomNumber();
      const float y = randomNumber();
      const std::vector<GridWidgetState> before = m_layout->widgets();
      if (m_layout->add(std::move(widget), screen, randomSize(), x, y)) {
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
      const std::string type = it->type;
      const bool enabled = !it->enabled;
      SEED_CHECK(m_layout->update(id, type, enabled, settings));
      m_expected[marker] = {type, enabled, settings};
    }

    void save() { m_disk = throughDisk(m_layout->widgets()); }

    void restart() {
      m_layout = std::make_unique<WidgetLayout>();
      m_layout->setFootprint(clockFootprint);
      m_layout->load(m_disk, kVersion);
      setScreens();
      m_expected.clear();
      for (const GridWidgetState& widget : m_disk) {
        m_expected.emplace(markerOf(widget), expectedOf(widget));
      }
      m_converted.clear();
      // What was on disk in the grid form is never read back as an old place.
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
        SEED_CHECK(!isOld(widget));
        // Waiting: saved with its home, so it is never lost.
        if (!shownIds.contains(widget.id)) {
          const auto& spot = std::get<GridSpot>(widget.spot);
          SEED_CHECK(spot.home.has_value() && *spot.home == spot.place);
        }
      }

      const std::vector<GridWidgetState> before = widgets;
      const std::vector<PlacedWidget> shown = m_layout->shown();
      setScreens();
      SEED_CHECK(m_layout->widgets() == before);

      WidgetLayout restarted;
      restarted.setFootprint(clockFootprint);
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

  void checkFootprints() {
    const LayoutScreen screen = makeScreen("DP-1", 1920.0F, 1080.0F);
    int columns = 4;
    const auto footprint = [&columns](
                               GridWidgetState& widget, const LayoutScreen&, const desktop_widgets::WidgetBox& box
                           ) -> std::optional<GridSpan> {
      if (widget.type != "clock") {
        return std::nullopt;
      }
      // As the desktop does for a clock saved without a size: it takes one from its old box.
      widget.settings.try_emplace("size", static_cast<double>(box.width));
      return GridSpan{columns, 2};
    };
    GridWidgetState old = oldWidget("clock", "DP-1", 960.0F, 200.0F, 500.0F, 200.0F);
    old.type = "clock";
    // A version 3 file from before footprints keeps its named size for every other widget.
    GridWidgetState card = gridWidget("card", "DP-1", WidgetSize::Medium, {0, 3, 0});
    card.type = "weather";

    WidgetLayout layout;
    layout.setFootprint(footprint);
    layout.load({old, card}, kVersion);
    layout.setScreens({screen});
    TEST_CHECK((spotOf(layout, "clock").size == GridSpan{4, 2}));
    TEST_CHECK(spotOf(layout, "card").size == GridSpan(WidgetSize::Medium));
    TEST_CHECK(std::get<double>(layout.widgets().front().settings.at("size")) == 500.0);
    const GridPlace place = spotOf(layout, "clock").place;

    // Columns and rows survive the file.
    WidgetLayout restarted;
    restarted.load(throughDisk(layout.widgets()), kVersion);
    restarted.setScreens({screen});
    TEST_CHECK((spotOf(restarted, "clock").size == GridSpan{4, 2}));
    TEST_CHECK(spotOf(restarted, "clock").place == place);
    TEST_CHECK(spotOf(restarted, "card").size == GridSpan(WidgetSize::Medium));

    TEST_CHECK(!layout.resize("clock", WidgetSize::Small));
    TEST_CHECK((spotOf(layout, "clock").size == GridSpan{4, 2}));

    // A changed footprint keeps the widget where there is room for it.
    columns = 5;
    const GridWidgetState& clock = layout.widgets().front();
    TEST_CHECK(layout.update("clock", clock.type, clock.enabled, clock.settings));
    TEST_CHECK((spotOf(layout, "clock").size == GridSpan{5, 2}));
    TEST_CHECK(spotOf(layout, "clock").place == place);

    // Settings can be tried before they are taken: where the clock would lie, or that it has no room.
    columns = 6;
    const auto tried = layout.previewSettings("clock", clock.settings);
    TEST_CHECK(tried.has_value());
    TEST_CHECK((tried->size == GridSpan{6, 2}));
    TEST_CHECK((spotOf(layout, "clock").size == GridSpan{5, 2}));
    TEST_CHECK(!layout.previewSettings("gone", {}).has_value());
    WidgetLayout full;
    full.setFootprint(footprint);
    full.setScreens({makeScreen("DP-1", 900.0F, 400.0F)});
    columns = 2;
    GridWidgetState alone = old;
    alone.spot = OldPlace{};
    full.load({gridWidget("beside", "DP-1", WidgetSize::Large, {2, 0, 0})}, kVersion);
    TEST_CHECK(full.add(std::move(alone), "DP-1", WidgetSize::Small, 0.0F, 0.0F));
    columns = 3;
    TEST_CHECK(!full.previewSettings("clock", {{"size", 200.0}}).has_value());
    columns = 5;

    GridWidgetState added;
    added.id = "second";
    added.type = "clock";
    TEST_CHECK(layout.add(std::move(added), "DP-1", WidgetSize::Small, 0.0F, 1000.0F));
    TEST_CHECK((spotOf(layout, "second").size == GridSpan{5, 2}));

    // The old editor's resize of a clock resizes its digits.
    TEST_CHECK(layout.update("clock", "clock", true, {{"size", 100.0}}));
    auto base = desktop_widgets::editorWidgets(layout);
    auto edited = base;
    const auto resized = std::ranges::find(edited, "clock", &DesktopWidgetState::id);
    TEST_CHECK(resized != edited.end());
    resized->boxWidth *= 2.0F;
    resized->boxHeight *= 2.0F;
    TEST_CHECK(desktop_widgets::applyEditorWidgets(layout, base, edited));
    TEST_CHECK(std::get<double>(layout.widgets().front().settings.at("size")) == 200.0);
    TEST_CHECK((spotOf(layout, "clock").size == GridSpan{5, 2}));

    // A footprint larger than a small screen is cut to its grid and comes back on the large one.
    const LayoutScreen small = makeScreen("DP-1", 640.0F, 480.0F);
    layout.setScreens({small});
    TEST_CHECK((spotOf(layout, "clock").size == GridSpan{small.grid.columns, 2}));
    layout.setScreens({screen});
    TEST_CHECK((spotOf(layout, "clock").size == GridSpan{5, 2}));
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

    TEST_CHECK(spotOf(layout, "unsized").size == WidgetSize::Small);
    TEST_CHECK((spotOf(layout, "unsized").place == GridPlace{0, 0, 0}));
    TEST_CHECK(spotOf(layout, "wide").size == WidgetSize::Medium);
    TEST_CHECK(spotOf(layout, "scaled").size == WidgetSize::Large);
    TEST_CHECK(spotOf(layout, "scaled").place.column > screen.grid.columns / 2);
    TEST_CHECK(spotOf(layout, "scaled").place.row > 0);
    // Taken in saved order: the second goes to the nearest free cell, without a home.
    TEST_CHECK(!(spotOf(layout, "same-spot").place == GridPlace{0, 0, 0}));
    TEST_CHECK(!spotOf(layout, "same-spot").home);
    const GridWidgetState untouched = oldWidget("away", "HDMI-A-1", 50.0F, 60.0F, 10.0F, 20.0F, 30.0F, 40.0F);
    TEST_CHECK(layout.widgets()[4] == untouched);
    TEST_CHECK(layout.shown().size() == 4);

    layout.setScreens({screen, makeScreen("HDMI-A-1", 1280.0F, 720.0F)});
    TEST_CHECK(layout.shown().size() == 5);
    TEST_CHECK(!isOld(layout.widgets()[4]));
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
    TEST_CHECK(!layout.resize("a", WidgetSize::Large));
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
    TEST_CHECK(spotOf(layout, "c").home == (GridPlace{8, 3, 0}));
    layout.setScreens({one});
    TEST_CHECK(one.grid.columns == 1 && one.grid.rows == 1);
    TEST_CHECK(layout.shown().size() == 1 && layout.shown()[0].widget.id == "c");
    TEST_CHECK(spotOf(layout, "a").home == (GridPlace{0, 0, 0}));
    TEST_CHECK(spotOf(layout, "b").home == (GridPlace{4, 0, 0}));
    layout.setScreens({full});
    TEST_CHECK(layout.widgets() == original);

    // An old widget that fits no cell of this grid waits with a place, and is never lost. Its box is the Large size
    // at this grid's scale of 2.
    WidgetLayout small;
    small.load({oldWidget("big", "DP-1", 200.0F, 200.0F, 672.0F, 672.0F)}, 2);
    small.setScreens({one});
    TEST_CHECK(small.shown().empty());
    TEST_CHECK(spotOf(small, "big").size == WidgetSize::Large && spotOf(small, "big").home);
    small.setScreens({full});
    TEST_CHECK(small.shown().size() == 1);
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
    TEST_CHECK(layout.move("nan", "DP-1", kNan, kInfinity));
    checkScreenBounds(layout, {screen}, 0);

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
    TEST_CHECK(layout.add(oldWidget(layout.widgets()[2].id, "", 0, 0), "DP-1", WidgetSize::Small, 0.0F, 0.0F));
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
    TEST_CHECK(!layout.resize("a", WidgetSize::Large));
    TEST_CHECK(!layout.add(oldWidget("b", "", 0, 0), "DP-1", WidgetSize::Small, 0.0F, 0.0F));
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

  void checkFullGridRefusesAdd() {
    WidgetLayout layout;
    layout.load({gridWidget("a", "DP-1", WidgetSize::Small, {0, 0, 0})}, kVersion);
    layout.setScreens({makeScreen("DP-1", 420.0F, 460.0F, 2.0F)});
    const auto before = layout.widgets();
    TEST_CHECK(!layout.add(oldWidget("b", "", 0, 0), "DP-1", WidgetSize::Small, 0.0F, 0.0F));
    TEST_CHECK(layout.widgets() == before);
  }

  // The old editor's edits, and a config reload between two of them.
  void checkEditorAdapter() {
    const LayoutScreen first = makeScreen("DP-1", 1920.0F, 1080.0F);
    const LayoutScreen second = makeScreen("DP-2", 1280.0F, 720.0F);
    WidgetLayout layout;
    // A widget that takes named sizes; a clock's resize is checkFootprints'.
    GridWidgetState card = gridWidget("b", "DP-1", WidgetSize::Small, {4, 0, 0});
    card.type = "weather";
    layout.load(
        {
            gridWidget("a", "DP-1", WidgetSize::Small, {0, 0, 0}),
            card,
            oldWidget("away", "HDMI-A-1", 5.0F, 5.0F),
        },
        kVersion
    );
    layout.setScreens({first, second});

    auto base = desktop_widgets::editorWidgets(layout);
    TEST_CHECK(base.size() == 2 && base[0].boxWidth == 160.0F && base[0].outputName == "DP-1");
    auto edited = base;

    // Rotate and flip do nothing.
    edited[0].rotationRad = 1.0F;
    edited[0].flipX = true;
    auto before = layout.widgets();
    TEST_CHECK(!desktop_widgets::applyEditorWidgets(layout, base, edited));
    TEST_CHECK(layout.widgets() == before && edited[0].rotationRad == 0.0F && !edited[0].flipX);

    // A move onto a taken place goes to the nearest free one.
    edited[0].cx = edited[1].cx;
    edited[0].cy = edited[1].cy;
    TEST_CHECK(desktop_widgets::applyEditorWidgets(layout, base, edited));
    TEST_CHECK(!(spotOf(layout, "a").place == spotOf(layout, "b").place));
    TEST_CHECK(spotOf(layout, "b").place == (GridPlace{4, 0, 0}));
    // The editor is told where the widget went.
    TEST_CHECK(edited.size() == 2 && (edited[0].cx != edited[1].cx || edited[0].cy != edited[1].cy));

    // A resize picks the nearest size.
    edited[1].boxWidth = 330.0F;
    edited[1].boxHeight = 320.0F;
    TEST_CHECK(desktop_widgets::applyEditorWidgets(layout, base, edited));
    TEST_CHECK(spotOf(layout, "b").size == WidgetSize::Large && edited[1].boxWidth == 336.0F);

    // A config reload while editing: the edit applies to the reloaded layout.
    auto reloaded = layout.widgets();
    reloaded.push_back(gridWidget("from-config", "DP-1", WidgetSize::Small, {0, 3, 0}));
    layout.load(reloaded, kVersion);
    edited[0].cx = second.width / 2.0F;
    edited[0].cy = second.height / 2.0F;
    edited[0].outputName = "DP-2";
    TEST_CHECK(desktop_widgets::applyEditorWidgets(layout, base, edited));
    TEST_CHECK(std::ranges::find(layout.widgets(), "a", &GridWidgetState::id)->outputName == "DP-2");
    TEST_CHECK(std::ranges::contains(layout.widgets(), "from-config", &GridWidgetState::id));
    TEST_CHECK(edited.size() == 3);

    // Add, disable and remove.
    DesktopWidgetState added;
    added.id = "new";
    added.outputName = "DP-1";
    added.cx = 960.0F;
    added.cy = 540.0F;
    edited.push_back(added);
    edited[0].enabled = false;
    TEST_CHECK(desktop_widgets::applyEditorWidgets(layout, base, edited));
    TEST_CHECK(spotOf(layout, "new").size == WidgetSize::Small);
    TEST_CHECK(!std::ranges::find(layout.widgets(), "a", &GridWidgetState::id)->enabled);
    std::erase_if(edited, [](const DesktopWidgetState& widget) { return widget.id == "b"; });
    TEST_CHECK(desktop_widgets::applyEditorWidgets(layout, base, edited));
    TEST_CHECK(!std::ranges::contains(layout.widgets(), "b", &GridWidgetState::id));
    // The widget of an absent screen was never in the editor and is kept.
    TEST_CHECK(std::ranges::contains(layout.widgets(), "away", &GridWidgetState::id));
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
      TEST_CHECK(readText(home.overrides).find("column") == std::string::npos);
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
    newer.replace(newer.find("schema_version = 2"), 18, "schema_version = 4");
    const Home home = makeHome(root, newer);
    const std::string original = readText(home.overrides);
    ConfigService config;
    TEST_CHECK(config.config().features.get<DesktopWidgetsConfig>().schemaVersion == 4);
    TEST_CHECK(!widgets::setDesktopWidgetsState(config, converted(config)));
    settleWrites();
    TEST_CHECK(readText(home.overrides) == original);
    TEST_CHECK(!std::filesystem::exists(home.copy));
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

int main() {
  checkConversion();
  checkScreenGoneOrRenamed();
  checkScaleAndSmallGrid();
  checkHostileNumbers();
  checkIds();
  checkUnknownSize();
  checkNewerVersion();
  checkTwoScreensOneName();
  checkFullGridRefusesAdd();
  checkEditorAdapter();
  checkFootprints();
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
  checkFileModel(root);
  removeTree(root);
  return 0;
}
