#include "shell/editor/screen_look.h"

#include "lockscreen/lockscreen_settings.h"
#include "protocols/toml.h" // IWYU pragma: keep
#include "shell/auth/clock_style.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/desktop_widget_features.h"
#include "shell/desktop/widget_catalogue.h"
#include "shell/desktop/widget_layout.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <sstream>
#include <system_error>

namespace editor {
  namespace {

    using desktop_widgets::WidgetSize;

    constexpr std::int64_t kVersion = 1;

    enum class Corner : std::uint8_t { TopStart, TopEnd, UnderClock };

    struct ReadyWidget {
      std::string_view type;
      WidgetSize size;
    };

    struct ReadyScreen {
      // Of the clock, in thousandths of the screen.
      ClockAt clock;
      Corner corner;
      std::array<ReadyWidget, 2> widgets;
      std::size_t count;
    };

    // By the order of looks().
    constexpr std::array<ReadyScreen, 6> kScreens{{
        {{500, 340}, Corner::UnderClock, {{{"weather", WidgetSize::Medium}, {"battery", WidgetSize::Small}}}, 2},
        {{148, 220}, Corner::TopEnd, {}, 0},
        {{500, 400}, Corner::TopEnd, {{{"month", WidgetSize::Small}}}, 1},
        {{500, 270}, Corner::UnderClock, {{{"media_player", WidgetSize::Medium}}}, 1},
        {{500, 310}, Corner::TopStart, {{{"weather", WidgetSize::Medium}}}, 1},
        {{234, 296}, Corner::TopEnd, {{{"weather", WidgetSize::Small}, {"world_clock", WidgetSize::Small}}}, 2},
    }};

    // The sizes of looks() are for a screen of this size.
    constexpr float kDrawnWidth = 1280.0F;
    constexpr float kDrawnHeight = 720.0F;
    // Of the digits, in em; of a poster with the day over them.
    constexpr float kDigits = 0.76F;
    constexpr float kPosterDigits = 1.8F;

    constexpr float kEdge = 48.0F;
    constexpr float kTop = 84.0F;
    constexpr float kGap = 16.0F;
    // Under the clock and over the password.
    constexpr float kUnderClock = 0.58F;

    bool near(float a, float b, float by) { return std::abs(a - b) <= by; }

    bool sameSpot(const DesktopSpot& a, const DesktopSpot& b) {
      const auto* left = std::get_if<FreeSpot>(&a);
      const auto* right = std::get_if<FreeSpot>(&b);
      if (left == nullptr || right == nullptr) {
        return a == b;
      }
      return near(left->x, right->x, 0.002F) && near(left->y, right->y, 0.002F)
          && near(left->width, right->width, 1.5F) && near(left->height, right->height, 1.5F);
    }

    bool isClock(const GridWidgetState& widget) {
      return widget.enabled && widget.type == desktop_clock::kClockType && desktop_clock::drawsClock(widget.settings);
    }

    std::string stringAt(const toml::table& table, std::string_view key, std::string_view otherwise) {
      return table[key].value_or(std::string(otherwise));
    }

  } // namespace

  ScreenLook readyLook(std::size_t index, const PictureColours& colours, const LookScreen& screen) {
    const std::size_t at = std::min(index, looks().size() - 1);
    const ReadyScreen& ready = kScreens[at];
    ScreenLook look{.clock = lookFor(looks()[at], colours), .place = clockPlaceText(ready.clock)};
    const float grown = std::min(screen.width / kDrawnWidth, screen.height / kDrawnHeight);
    const float em = std::clamp(
        std::round(clockSizeFor(look.clock.size) * grown), static_cast<float>(kClockSizeMin),
        static_cast<float>(kClockSizeMax)
    );
    look.clock.size = std::format("{:.0f}", em);
    const std::span<const ReadyWidget> widgets(ready.widgets.data(), ready.count);
    float across = kGap * static_cast<float>(widgets.empty() ? 0 : widgets.size() - 1);
    for (const ReadyWidget& widget : widgets) {
      across += desktop_widgets::extentOf(widget.size).width;
    }
    // A screen too narrow or too low for them shows the clock alone.
    if (across + 2.0F * kEdge > screen.width || screen.height < 600.0F) {
      return look;
    }
    if (ready.corner == Corner::UnderClock) {
      // The cards keep their size on every screen: the digits end over them.
      const float half = em * (clockStyleById(look.clock.style).layout == ClockLayout::Poster ? kPosterDigits : kDigits) * 0.5F;
      const float cards = screen.height * kUnderClock - desktop_widgets::extentOf(widgets.front().size).height * 0.5F;
      const float middle = std::min(static_cast<float>(ready.clock.y) / 1000.0F * screen.height, cards - kGap - half);
      look.place = clockPlaceText(
          {.x = ready.clock.x, .y = static_cast<int>(std::lround(middle / screen.height * 1000.0F))}
      );
    }
    float x = ready.corner == Corner::TopStart ? kEdge
        : ready.corner == Corner::TopEnd       ? screen.width - kEdge - across
                                               : (screen.width - across) * 0.5F;
    for (const ReadyWidget& widget : widgets) {
      const desktop_widgets::WidgetExtent size = desktop_widgets::extentOf(widget.size);
      const float middle =
          ready.corner == Corner::UnderClock ? screen.height * kUnderClock : kTop + size.height * 0.5F;
      std::unordered_map<std::string, WidgetSettingValue> settings;
      if (const desktop_edit::CatalogueEntry* entry = desktop_edit::entryOf(widget.type)) {
        settings = entry->newSettings;
      }
      look.widgets.push_back({
          .id = std::format("look-{}", look.widgets.size()),
          .type = std::string(widget.type),
          .settings = std::move(settings),
          .spot =
              FreeSpot{
                  .x = (x + size.width * 0.5F) / screen.width,
                  .y = middle / screen.height,
                  .width = size.width,
                  .height = size.height,
              },
      });
      x += size.width + kGap;
    }
    return look;
  }

  ScreenLook
  lockScreenLook(const LockscreenConfig& lock, std::optional<std::string> picture, std::vector<GridWidgetState> widgets) {
    return {
        .picture = std::move(picture),
        .clock = lookOf(lock),
        .place = lock.clockPlace,
        .layout = lock.layout,
        .theme = lock.theme,
        .seconds = lock.clockSeconds,
        .stacked = lock.clockStacked,
        .depth = lock.clockDepth,
        .row = lock.widgets,
        .widgets = std::move(widgets),
    };
  }

  ScreenLook desktopLook(std::optional<std::string> picture, std::vector<GridWidgetState> widgets) {
    return {.side = Side::Desktop, .picture = std::move(picture), .widgets = std::move(widgets)};
  }

  ScreenLook onSide(ScreenLook look, Side side) {
    if (look.side == side) {
      return look;
    }
    look.side = side;
    look.drawn.reset();
    if (side == Side::Desktop) {
      if (look.picture && look.picture->empty()) {
        look.picture.reset();
      }
      const ClockAt at = clockPlaceFor(look.place).value_or(ClockAt{});
      desktop_clock::SettingsMap settings = settingsOf(look.clock, {});
      settings.insert_or_assign("stacked", look.stacked);
      settings.insert_or_assign("behind", look.depth);
      look.widgets.insert(
          look.widgets.begin(),
          {.id = "look-clock",
           .type = std::string(desktop_clock::kClockType),
           .settings = std::move(settings),
           .spot = FreeSpot{.x = static_cast<float>(at.x) / 1000.0F, .y = static_cast<float>(at.y) / 1000.0F}}
      );
      return look;
    }
    if (const auto clock = std::ranges::find_if(look.widgets, isClock); clock != look.widgets.end()) {
      const desktop_clock::Settings settings = desktop_clock::settingsFrom(clock->settings);
      look.clock = lookOf(settings);
      look.stacked = settings.stacked;
      look.depth = settings.behind;
      if (const auto* spot = std::get_if<FreeSpot>(&clock->spot)) {
        look.place = clockPlaceText(
            {.x = static_cast<int>(std::lround(spot->x * 1000.0F)), .y = static_cast<int>(std::lround(spot->y * 1000.0F))}
        );
      }
      look.widgets.erase(clock);
    }
    std::erase_if(look.widgets, [](const GridWidgetState& widget) {
      const desktop_edit::CatalogueEntry* entry = desktop_edit::entryOf(widget.type);
      return entry == nullptr || entry->lock == desktop_edit::OnLock::No
          || desktop_edit::hiddenOnLock(widget.type, widget.settings);
    });
    return look;
  }

  void wear(const ScreenLook& look, LockscreenConfig& lock) {
    apply(look.clock, lock);
    if (look.holds == ScreenLook::Holds::Clock) {
      lock.theme = "andromeda";
      return;
    }
    lock.theme = look.theme;
    lock.layout = look.layout;
    lock.clockPlace = look.place;
    lock.clockSeconds = look.seconds;
    lock.clockStacked = look.stacked;
    lock.clockDepth = look.depth;
    lock.widgets = look.row;
    lock.placed = !look.widgets.empty();
  }

  bool pictureIsThere(const std::string& picture) {
    std::error_code error;
    return !picture.starts_with('/') || std::filesystem::exists(picture, error);
  }

  std::vector<GridWidgetState> widgetsOf(const ScreenLook& look, const std::string& output) {
    const auto stamp = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    std::vector<GridWidgetState> widgets = look.widgets;
    for (std::size_t i = 0; i < widgets.size(); ++i) {
      widgets[i].id = std::format("look-{:016x}-{}", stamp, i);
      widgets[i].outputName = output;
    }
    return widgets;
  }

  bool sameScreen(const ScreenLook& a, const ScreenLook& b) {
    if (a.picture && b.picture && *a.picture != *b.picture) {
      return false;
    }
    if (a.holds != b.holds || a.side != b.side) {
      return false;
    }
    if (a.side == Side::LockScreen
        && !(a.clock == b.clock
             && a.place == b.place
             && a.layout == b.layout
             && a.theme == b.theme
             && a.seconds == b.seconds
             && a.stacked == b.stacked
             && a.depth == b.depth
             && a.row == b.row)) {
      return false;
    }
    return std::ranges::equal(a.widgets, b.widgets, [](const GridWidgetState& left, const GridWidgetState& right) {
      if (left.type != right.type || left.enabled != right.enabled || !sameSpot(left.spot, right.spot)) {
        return false;
      }
      return isClock(left) ? desktop_clock::settingsFrom(left.settings) == desktop_clock::settingsFrom(right.settings)
                           : andromeda::config::storedSettingsEqual(left.settings, right.settings);
    });
  }

  bool hasClock(const ScreenLook& look, const ClockLook& clock) {
    if (look.side == Side::LockScreen) {
      return look.clock == clock;
    }
    const auto main = std::ranges::find_if(look.widgets, isClock);
    return main != look.widgets.end()
        && desktop_clock::settingsFrom(settingsOf(clock, main->settings)) == desktop_clock::settingsFrom(main->settings);
  }

  std::string textOf(const ScreenLook& look) {
    if (look.holds == ScreenLook::Holds::Clock) {
      return keptText(look.clock);
    }
    toml::table table;
    table.insert("version", kVersion);
    table.insert("side", look.side == Side::Desktop ? "desktop" : "lock");
    if (look.picture) {
      table.insert("picture", *look.picture);
    }
    if (look.side == Side::LockScreen) {
      toml::array row;
      for (const std::string& each : look.row) {
        row.push_back(each);
      }
      table.insert("clock", keptText(look.clock));
      table.insert("place", look.place);
      table.insert("layout", look.layout);
      table.insert("theme", look.theme);
      table.insert("seconds", look.seconds);
      table.insert("stacked", look.stacked);
      table.insert("depth", look.depth);
      table.insert("row", std::move(row));
      if (look.drawn) {
        table.insert(
            "drawn",
            toml::table{
                {"size", look.drawn->size},
                {"x", look.drawn->x},
                {"y", look.drawn->y},
                {"weight", look.drawn->weight},
                {"variations", look.drawn->variations},
            }
        );
      }
    }
    table.insert(
        "widgets", widgets::detail::writePlacedSection(true, kDesktopWidgetsSchemaVersion, {}, look.widgets)
    );
    std::ostringstream out;
    out << table;
    return out.str();
  }

  std::optional<ScreenLook> lookFrom(std::string_view text) {
    if (std::optional<ClockLook> clock = keptLook(text)) {
      return ScreenLook{.holds = ScreenLook::Holds::Clock, .clock = std::move(*clock)};
    }
    toml::table table;
    try {
      table = toml::parse(text);
    } catch (const toml::parse_error&) {
      return std::nullopt;
    }
    const auto* section = table["widgets"].as_table();
    const std::string side = stringAt(table, "side", {});
    if (table["version"].value_or(std::int64_t{0}) != kVersion || section == nullptr
        || (side != "desktop" && side != "lock")) {
      return std::nullopt;
    }
    ScreenLook look{.side = side == "desktop" ? Side::Desktop : Side::LockScreen};
    look.picture = table["picture"].value<std::string>();
    if (look.side == Side::LockScreen) {
      std::optional<ClockLook> clock = keptLook(stringAt(table, "clock", {}));
      if (!clock) {
        return std::nullopt;
      }
      look.clock = std::move(*clock);
      look.place = stringAt(table, "place", {});
      look.layout = stringAt(table, "layout", look.layout);
      look.theme = stringAt(table, "theme", look.theme);
      look.seconds = table["seconds"].value_or(look.seconds);
      look.stacked = table["stacked"].value_or(look.stacked);
      look.depth = table["depth"].value_or(look.depth);
      if (const auto* row = table["row"].as_array()) {
        for (const toml::node& each : *row) {
          if (const auto value = each.value<std::string>()) {
            look.row.push_back(*value);
          }
        }
      }
      if (const auto* drawn = table["drawn"].as_table()) {
        const auto share = [&](std::string_view key) {
          return std::clamp((*drawn)[key].value_or(0.0F), 0.0F, 1.0F);
        };
        look.drawn = ScreenLook::Drawn{
            .size = share("size"),
            .x = share("x"),
            .y = share("y"),
            .weight = (*drawn)["weight"].value_or(0),
            .variations = stringAt(*drawn, "variations", {}),
        };
      }
    }
    bool enabled = true;
    std::int32_t version = 0;
    DesktopWidgetsGridState grid;
    widgets::detail::readPlacedWidgets(
        *section, desktop_settings::lockscreenWidgetsKind(), enabled, version, grid, look.widgets
    );
    if (version > kDesktopWidgetsSchemaVersion) {
      return std::nullopt;
    }
    return look;
  }

} // namespace editor
