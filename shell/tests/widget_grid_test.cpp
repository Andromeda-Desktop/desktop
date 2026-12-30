#include "widgets/widget_grid.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <print>
#include <random>
#include <string>
#include <utility>
#include <vector>

#define SEED_CHECK(expression)                                                                                         \
  do {                                                                                                                 \
    if (!(expression)) {                                                                                               \
      std::println(stderr, "seed: {}", seed);                                                                          \
      ::noctalia::test::failCheck(#expression);                                                                        \
    }                                                                                                                  \
  } while (false)

namespace {

  using desktop_widgets::GridItem;
  using desktop_widgets::GridPlace;
  using desktop_widgets::GridSpan;
  using desktop_widgets::GridSpec;
  using desktop_widgets::WidgetBox;
  using desktop_widgets::WidgetSize;

  constexpr std::array kSizes{WidgetSize::Mini, WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large};
  constexpr std::array kScales{1.0F, 1.25F, 1.5F, 2.0F};

  struct Layout {
    std::vector<GridItem> shown;
    std::vector<GridItem> waiting;

    bool operator==(const Layout&) const = default;
  };

  GridSpec makeGrid(int columns, int rows, float scale) {
    const float width = static_cast<float>(columns * 176 - 16) * scale + 48.0F;
    const float height = static_cast<float>(rows * 176 - 16) * scale + 48.0F;
    return desktop_widgets::gridFor(width, height, 24.0F, scale);
  }

  bool overlap(const WidgetBox& a, const WidgetBox& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
  }

  void checkLayout(const GridSpec& spec, const Layout& layout, std::vector<std::string> expectedIds, unsigned seed) {
    const float right = spec.originX + static_cast<float>(spec.columns * 176 - 16) * spec.scale;
    const float bottom = spec.originY + static_cast<float>(spec.rows * 176 - 16) * spec.scale;
    std::vector<std::string> ids;
    for (std::size_t i = 0; i < layout.shown.size(); ++i) {
      const GridItem& item = layout.shown[i];
      ids.push_back(item.id);
      const WidgetBox box = desktop_widgets::boxOf(spec, item.place, item.size);
      // A free item may leave the cells for the margin round them, not the screen.
      const float outX = item.size.fine ? spec.originX : 0.0F;
      const float outY = item.size.fine ? spec.originY : 0.0F;
      SEED_CHECK(box.x >= spec.originX - outX && box.y >= spec.originY - outY);
      SEED_CHECK(box.x + box.width <= right + outX && box.y + box.height <= bottom + outY);
      for (std::size_t j = i + 1; j < layout.shown.size(); ++j) {
        const GridItem& other = layout.shown[j];
        SEED_CHECK(!overlap(box, desktop_widgets::boxOf(spec, other.place, other.size)));
      }
    }
    for (const GridItem& item : layout.waiting) {
      ids.push_back(item.id);
      SEED_CHECK(item.home.has_value());
    }
    std::ranges::sort(ids);
    std::ranges::sort(expectedIds);
    SEED_CHECK(ids == expectedIds);
  }

  class Sequence {
  public:
    explicit Sequence(unsigned startSeed) : seed(startSeed), m_random(startSeed), m_spec(randomGrid()) {}

    void run() {
      const int initial = roll(1, 14);
      for (int i = 0; i < initial; ++i) {
        place();
      }
      checkGrowBack();
      for (int step = 0; step < 24; ++step) {
        switch (roll(0, 4)) {
        case 0:
          place();
          break;
        case 1:
          moveOne();
          break;
        case 2:
          resizeOne();
          break;
        case 3:
          refitTo(randomGrid());
          break;
        default:
          checkGrowBack();
          break;
        }
        checkLayout(m_spec, m_layout, m_ids, seed);
      }
    }

  private:
    int roll(int low, int high) { return std::uniform_int_distribution<int>(low, high)(m_random); }

    GridSpec randomGrid() {
      const int columns = roll(1, 12);
      const int rows = roll(1, 7);
      return makeGrid(columns, rows, kScales[static_cast<std::size_t>(roll(0, 3))]);
    }

    // A named size, a footprint of its own, or a free one as a clock has.
    GridSpan randomSize() {
      switch (roll(0, 5)) {
      case 0:
        return {roll(1, 6), roll(1, 3)};
      case 1:
        return GridSpan::freely(static_cast<float>(roll(60, 900)), static_cast<float>(roll(60, 500)));
      default:
        break;
      }
      return kSizes[static_cast<std::size_t>(roll(0, 3))];
    }

    GridPlace randomPlace() {
      const int column = roll(-1, 12);
      const int row = roll(-1, 7);
      return {column, row, roll(0, 3)};
    }

    std::string randomId() {
      if (m_layout.shown.empty() || roll(0, 9) == 0) {
        return "missing";
      }
      return m_layout.shown[static_cast<std::size_t>(roll(0, static_cast<int>(m_layout.shown.size()) - 1))].id;
    }

    void place() {
      const GridSpan size = randomSize();
      const auto free = desktop_widgets::nearestFree(m_spec, m_layout.shown, size, randomPlace());
      if (!free) {
        return;
      }
      const std::string id = std::to_string(m_ids.size());
      const GridItem item{id, size, *free};
      SEED_CHECK(desktop_widgets::fits(m_spec, m_layout.shown, item));
      m_layout.shown.push_back(item);
      m_ids.push_back(id);
    }

    void moveOne() {
      const std::string id = randomId();
      const Layout before = m_layout;
      if (!desktop_widgets::move(m_spec, m_layout.shown, id, randomPlace())) {
        SEED_CHECK(m_layout == before);
        return;
      }
      SEED_CHECK(!std::ranges::find(m_layout.shown, id, &GridItem::id)->home);
    }

    void resizeOne() {
      const std::string id = randomId();
      const GridSpan size = randomSize();
      const Layout before = m_layout;
      if (!desktop_widgets::resize(m_spec, m_layout.shown, id, size)) {
        SEED_CHECK(m_layout == before);
        return;
      }
      const auto item = std::ranges::find(m_layout.shown, id, &GridItem::id);
      SEED_CHECK(item->size == size && !item->home);
    }

    void refitTo(const GridSpec& spec) {
      m_spec = spec;
      desktop_widgets::refit(m_spec, m_layout.shown, m_layout.waiting);
      Layout again = m_layout;
      desktop_widgets::refit(m_spec, again.shown, again.waiting);
      SEED_CHECK(again == m_layout);
      checkLayout(m_spec, m_layout, m_ids, seed);
    }

    void checkGrowBack() {
      const bool untouched = m_layout.waiting.empty()
          && std::ranges::none_of(m_layout.shown, [](const GridItem& item) { return item.home.has_value(); });
      if (!untouched) {
        return;
      }
      const GridSpec original = m_spec;
      const std::vector<GridItem> before = m_layout.shown;
      const int refits = roll(1, 5);
      for (int i = 0; i < refits; ++i) {
        refitTo(randomGrid());
      }
      refitTo(original);
      SEED_CHECK(m_layout.waiting.empty());
      SEED_CHECK(m_layout.shown.size() == before.size());
      for (const GridItem& item : before) {
        const auto now = std::ranges::find(m_layout.shown, item.id, &GridItem::id);
        SEED_CHECK(now != m_layout.shown.end());
        SEED_CHECK(*now == item);
      }
    }

    unsigned seed;
    std::mt19937 m_random;
    GridSpec m_spec;
    Layout m_layout;
    std::vector<std::string> m_ids;
  };

  void checkGeometry() {
    const GridSpec spec = desktop_widgets::gridFor(1000.0F, 600.0F, 24.0F, 1.0F);
    TEST_CHECK(spec.columns == 5 && spec.rows == 3);
    TEST_CHECK(spec.originX == 68.0F && spec.originY == 44.0F);
    const WidgetBox large = desktop_widgets::boxOf(spec, {1, 1, 0}, WidgetSize::Large);
    TEST_CHECK(large.x == 244.0F && large.y == 220.0F && large.width == 336.0F && large.height == 336.0F);
    const WidgetBox mini = desktop_widgets::boxOf(spec, {0, 0, 3}, WidgetSize::Mini);
    TEST_CHECK(mini.x == 156.0F && mini.y == 132.0F && mini.width == 72.0F && mini.height == 72.0F);
    const WidgetBox scaled = desktop_widgets::boxOf(makeGrid(2, 1, 1.5F), {0, 0, 0}, WidgetSize::Medium);
    TEST_CHECK(scaled.width == 504.0F && scaled.height == 240.0F);

    const GridSpec tiny = desktop_widgets::gridFor(10.0F, 10.0F, 24.0F, 2.0F);
    TEST_CHECK(tiny.columns == 1 && tiny.rows == 1);
    TEST_CHECK(!desktop_widgets::placeAt(tiny, 0.0F, 0.0F, WidgetSize::Medium));
    TEST_CHECK(!desktop_widgets::nearestFree(tiny, {}, WidgetSize::Large, {}));

    TEST_CHECK((desktop_widgets::placeAt(spec, -500.0F, 9000.0F, WidgetSize::Small) == GridPlace{0, 2, 0}));
    TEST_CHECK((desktop_widgets::placeAt(spec, 9000.0F, -500.0F, WidgetSize::Large) == GridPlace{3, 0, 0}));
  }

  void checkSpans() {
    const GridSpec spec = makeGrid(6, 3, 1.0F);
    const WidgetBox wide = desktop_widgets::boxOf(spec, {1, 0, 0}, {3, 2});
    TEST_CHECK(wide.x == 200.0F && wide.y == 24.0F && wide.width == 512.0F && wide.height == 336.0F);
    TEST_CHECK(desktop_widgets::namedSize({1, 1}) == WidgetSize::Small);
    TEST_CHECK(desktop_widgets::namedSize({2, 1}) == WidgetSize::Medium);
    TEST_CHECK(desktop_widgets::namedSize({2, 2}) == WidgetSize::Large);
    TEST_CHECK(desktop_widgets::namedSize(WidgetSize::Mini) == WidgetSize::Mini);
    TEST_CHECK(!desktop_widgets::namedSize({3, 1}));
    // A footprint takes every cell it covers.
    const std::vector<GridItem> items{{"clock", {4, 2}, {0, 0, 0}}};
    TEST_CHECK(!desktop_widgets::fits(spec, items, {"small", WidgetSize::Small, {3, 1, 0}}));
    TEST_CHECK(desktop_widgets::fits(spec, items, {"small", WidgetSize::Small, {4, 1, 0}}));
    TEST_CHECK((desktop_widgets::placeAt(spec, 9000.0F, 9000.0F, {4, 2}) == GridPlace{2, 1, 0}));
    TEST_CHECK(!desktop_widgets::nearestFree(spec, {}, {7, 1}, {}));
  }

  void checkFree() {
    const GridSpec spec = makeGrid(6, 4, 1.0F);
    const GridSpan clock = GridSpan::freely(410.0F, 250.0F);
    TEST_CHECK(clock.fine && clock.columns == 52 && clock.rows == 32);
    TEST_CHECK(!desktop_widgets::namedSize(clock));
    // It stands within half a step of wherever it is dropped.
    for (float x = 260.0F; x < 800.0F; x += 7.0F) {
      const auto place = desktop_widgets::placeAt(spec, x, 200.0F, clock);
      TEST_CHECK(place.has_value());
      const WidgetBox box = desktop_widgets::boxOf(spec, *place, clock);
      const float off = std::abs(box.x + box.width / 2.0F - x);
      const float middle = spec.originX + (6.0F * 176.0F - 16.0F) / 2.0F;
      TEST_CHECK(off <= 4.0F || (box.x + box.width / 2.0F == middle && off <= 12.0F));
    }
    // It reaches the margin round the cells and stays one step inside the screen.
    const WidgetBox corner = desktop_widgets::boxOf(spec, *desktop_widgets::placeAt(spec, 0.0F, 0.0F, clock), clock);
    TEST_CHECK(corner.x < spec.originX && corner.x >= 8.0F && corner.y < spec.originY && corner.y >= 8.0F);
    TEST_CHECK(desktop_widgets::nearestFree(spec, {}, desktop_widgets::freeRoom(spec), {}).has_value());
    // Only a real overlap keeps it from a place.
    const std::vector<GridItem> small{{"small", WidgetSize::Small, {0, 0, 0}}};
    TEST_CHECK(desktop_widgets::fits(spec, small, {"clock", clock, {20, 0, 0}}));
    TEST_CHECK(!desktop_widgets::fits(spec, small, {"clock", clock, {19, 0, 0}}));
    // A clock that took whole cells keeps its side of the screen, or its middle, and its top.
    const auto from = [&](const GridPlace& place) {
      const GridSpan cells{3, 2};
      return std::pair{
          desktop_widgets::boxOf(spec, place, cells),
          desktop_widgets::boxOf(spec, desktop_widgets::placeFor(spec, place, cells, clock), clock)
      };
    };
    const auto [leftWas, left] = from({0, 1, 0});
    TEST_CHECK(left.x == leftWas.x && left.y == leftWas.y);
    const auto [rightWas, right] = from({3, 0, 0});
    TEST_CHECK(right.x + right.width == rightWas.x + rightWas.width && right.y == rightWas.y);
    TEST_CHECK((desktop_widgets::placeFor(spec, {23, 21, 0}, clock, WidgetSize::Small) == GridPlace{1, 1, 0}));
  }

  void checkQuarters() {
    const GridSpec spec = makeGrid(1, 1, 1.0F);
    std::vector<GridItem> items;
    for (int quarter = 0; quarter < 4; ++quarter) {
      const GridItem mini{std::to_string(quarter), WidgetSize::Mini, {0, 0, quarter}};
      TEST_CHECK(desktop_widgets::fits(spec, items, mini));
      items.push_back(mini);
      TEST_CHECK(!desktop_widgets::fits(spec, items, {"small", WidgetSize::Small, {0, 0, 0}}));
    }
    TEST_CHECK(!desktop_widgets::fits(spec, items, {"extra", WidgetSize::Mini, {0, 0, 2}}));
    TEST_CHECK(!desktop_widgets::fits(spec, {}, {"extra", WidgetSize::Mini, {0, 0, 4}}));
  }

  void checkTies() {
    for (const float scale : kScales) {
      const GridSpec spec = makeGrid(3, 3, scale);
      std::vector<GridItem> items{{"centre", WidgetSize::Small, {1, 1, 0}}};
      const auto pick = [&] { return desktop_widgets::nearestFree(spec, items, WidgetSize::Small, {1, 1, 0}); };
      for (const GridPlace expected : {GridPlace{1, 0, 0}, {0, 1, 0}, {2, 1, 0}, {1, 2, 0}}) {
        TEST_CHECK(pick() == expected);
        items.push_back({std::to_string(items.size()), WidgetSize::Small, expected});
      }
      const std::vector<GridItem> taken{{"mini", WidgetSize::Mini, {0, 0, 0}}};
      TEST_CHECK((
          desktop_widgets::nearestFree(makeGrid(1, 1, scale), taken, WidgetSize::Mini, {0, 0, 0}) == GridPlace{0, 0, 1}
      ));
    }
  }

  void checkFullGrid() {
    const GridSpec spec = makeGrid(2, 1, 1.0F);
    std::vector<GridItem> items{{"a", WidgetSize::Small, {0, 0, 0}}, {"b", WidgetSize::Small, {1, 0, 0}}};
    for (const WidgetSize size : kSizes) {
      TEST_CHECK(!desktop_widgets::nearestFree(spec, items, size, {}));
    }
    const auto before = items;
    TEST_CHECK(!desktop_widgets::resize(spec, items, "a", WidgetSize::Medium));
    TEST_CHECK(items == before);
    TEST_CHECK(desktop_widgets::move(spec, items, "a", {1, 0, 0}));
    TEST_CHECK(items == before);
    TEST_CHECK(!desktop_widgets::move(spec, items, "missing", {}));
  }

  void checkHomes() {
    const GridSpec wide = makeGrid(4, 1, 1.0F);
    const GridSpec two = makeGrid(2, 1, 1.0F);
    const GridSpec one = makeGrid(1, 1, 1.0F);

    // A relocated item keeps its first home over a second shrink and returns to it.
    std::vector<GridItem> items{{"a", WidgetSize::Small, {3, 0, 0}}};
    std::vector<GridItem> waiting;
    desktop_widgets::refit(two, items, waiting);
    TEST_CHECK((items[0].place == GridPlace{1, 0, 0} && items[0].home == GridPlace{3, 0, 0}));
    desktop_widgets::refit(one, items, waiting);
    TEST_CHECK((items[0].place == GridPlace{0, 0, 0} && items[0].home == GridPlace{3, 0, 0}));
    desktop_widgets::refit(wide, items, waiting);
    TEST_CHECK((items[0].place == GridPlace{3, 0, 0} && !items[0].home));

    // A user-placed item is not displaced by an earlier item returning home.
    items = {{"relocated", WidgetSize::Small, {0, 0, 0}, GridPlace{1, 0, 0}}, {"user", WidgetSize::Small, {1, 0, 0}}};
    desktop_widgets::refit(two, items, waiting);
    TEST_CHECK((items[0].place == GridPlace{0, 0, 0} && items[0].home == GridPlace{1, 0, 0}));
    TEST_CHECK((items[1].place == GridPlace{1, 0, 0} && !items[1].home));

    // A user move or resize makes the new place the only one that counts.
    TEST_CHECK(desktop_widgets::move(wide, items, "relocated", {2, 0, 0}));
    TEST_CHECK(!items[0].home);
    items[0].home = GridPlace{3, 0, 0};
    TEST_CHECK(desktop_widgets::resize(wide, items, "relocated", WidgetSize::Medium));
    TEST_CHECK(!items[0].home);

    // No room: the item waits with its old place and returns on a larger grid.
    items = {{"a", WidgetSize::Small, {0, 0, 0}}, {"b", WidgetSize::Small, {1, 0, 0}}};
    desktop_widgets::refit(one, items, waiting);
    TEST_CHECK(items.size() == 1 && items[0].id == "a");
    TEST_CHECK(waiting.size() == 1 && waiting[0].id == "b");
    TEST_CHECK((waiting[0].place == GridPlace{1, 0, 0} && waiting[0].home == GridPlace{1, 0, 0}));
    desktop_widgets::refit(two, items, waiting);
    TEST_CHECK(waiting.empty() && items.size() == 2);
    TEST_CHECK((items[1].place == GridPlace{1, 0, 0} && !items[1].home));
  }

} // namespace

TEST_MAIN(widget_grid) {
  checkGeometry();
  checkSpans();
  checkFree();
  checkQuarters();
  checkTies();
  checkFullGrid();
  checkHomes();
  for (unsigned seed = 1; seed <= 4000; ++seed) {
    Sequence(seed).run();
  }
  return 0;
}
