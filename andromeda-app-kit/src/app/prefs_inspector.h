#pragma once

#include "render/scene/input_area.h"
#include "ui/controls/scroll_view.h"
#include "ui/themes/theme_package.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class AppWindow;
class Flex;
class Input;
class Node;
class Renderer;
struct KeyboardEvent;

class SlideSlot;

// The Preferences inspector shared by the apps: a live preview fills the window; every setting sits in one searchable
// column beside it, with sub-pages that slide in. The client owns the settings and what the preview shows: it hands
// over its groups on every refill and calls refill() when a setting changed.
class PrefsInspector {
public:
  // The page of the column that is not a sub-page.
  static constexpr const char* kMain = "";

  using Control = std::function<std::unique_ptr<Node>(float scale, float width)>; // width: the card's inner width

  struct Row {
    std::string label;
    std::string detail; // a second line under the label; empty for none
    Control control;
    bool wide = false;             // the control fills the card; no label column
    std::function<void()> onClick; // the whole row is the hit area, one control row high
    enum class Tone : std::uint8_t { Plain, Warning, Danger };
    Tone detailTone = Tone::Plain; // Warning and Danger put an alert glyph before the detail
    std::string keywords;          // searched like the label, never shown: what the control says (a chord, a choice)
    // A ghost icon button after the control, seen while the row is hovered or the button holds keyboard focus; it keeps
    // its place and stays reachable by Tab. A card with such a row also slides the hover pane between its rows.
    struct Reveal {
      std::string glyph;
      std::string tooltip;
      std::function<void()> onClick;
    };
    Reveal reveal;
  };
  // An error card: the alert symbol, the title and the detail, and the way out at the end.
  struct Notice {
    std::string title;
    std::string detail;
    std::string action; // the button's text; the button shows only with onAction
    std::function<void()> onAction;
  };
  struct Group {
    std::string pane; // kMain, or the id of a sub-page
    std::string title; // empty: no heading
    std::vector<Row> rows;
    bool bare = false;           // the rows sit on the window, not in a card (tile grids)
    std::vector<Notice> notices; // error cards that follow this group
    std::string footer;          // a line under the card; empty for none
  };
  // A sub-page: a back row to the main page, the title, a hint line and the cards of its groups.
  struct Page {
    std::string id;
    std::string title;
    std::string hint; // empty for none
  };
  struct Config {
    std::string title;             // the back row's text on a sub-page: what the main page is called
    std::string searchPlaceholder;
    std::function<std::string(const std::string& query)> noResults;
    std::function<std::vector<Group>()> groups;   // read on every refill
    std::function<std::vector<Notice>()> notices; // above the groups, whatever the page; may be empty
    std::function<std::vector<Page>()> pages;
    std::function<std::unique_ptr<Node>(Renderer& renderer, float scale, float width, float height)> preview;
    // A change of this key crossfades the old preview out over the new one.
    std::function<std::string()> previewKey;
    // Unscaled px from the preview card's edge to its text: the window's title starts on that line. 0: the window's own
    // title place.
    float previewInset = 0.0F;
    // Runs before the search shortcuts; true: the key is consumed.
    std::function<bool(const KeyboardEvent&)> firstKey;
    // A page was asked for (a row, the back row): the client drops state that belongs to the old page.
    std::function<void()> paneChanged;
  };

  PrefsInspector(AppWindow& window, Config config);
  ~PrefsInspector();
  PrefsInspector(const PrefsInspector&) = delete;
  PrefsInspector& operator=(const PrefsInspector&) = delete;

  // Rebuilds the preview and the column now (the search text, the page and the scroll stay).
  void refill() { refill(Transition::None); }
  // The same after the running callback returns: for a control's own callback, which a rebuild would destroy.
  void scheduleRefill();
  // Slides to a sub-page, or back to kMain; the search text is cleared.
  void showPane(std::string pane);

  // Control factories: each callback gets the new value.
  [[nodiscard]] static Control toggle(bool value, std::function<void(bool)> onChange, bool enabled = true);
  [[nodiscard]] static Control stepper(int value, int min, int max, std::string suffix, std::function<void(int)> onChange,
                                       bool enabled = true);
  [[nodiscard]] static Control segmented(std::vector<std::string> labels, std::size_t selected,
                                         std::function<void(std::size_t)> onChange);
  [[nodiscard]] static Control select(std::vector<std::string> options, std::size_t selected,
                                      std::function<void(std::size_t)> onChange);

  // The group's rows as the column draws them: one card, `width` wide. For a popover with the same rows. A non-empty
  // `query` marks its hits in the labels and details.
  [[nodiscard]] static std::unique_ptr<Flex> card(const Group& group, float scale, float width,
                                                  std::string_view query = {});

  // The installed font families with fixed-width faces, sorted without regard to case.
  [[nodiscard]] static std::vector<std::string> monoFamilies();

  // The selected tile's swatch with the accent check badge at its bottom-right corner.
  [[nodiscard]] static std::unique_ptr<Node> checked(std::unique_ptr<Node> swatch, bool on, float scale);
  // A clickable choice tile: the swatch (tileW x tileH, ringed and checked when on) over its name.
  [[nodiscard]] static std::unique_ptr<Node> tile(std::unique_ptr<Flex> swatch, std::string_view name, bool on, float scale,
                                                  float tileW, float tileH, bool ownRing,
                                                  std::function<void(const InputArea::PointerData&)> pick);
  // The theme choices in tiles, the tile that adds one last, the selected one ringed. A swatch's frame is the theme's
  // background; `draw` puts on it what this app shows of a theme, within `width` x `height` px.
  struct ThemeGrid {
    std::vector<desk::themes::ThemeChoice> choices;
    std::string selected; // a choice's id
    std::function<void(Flex& swatch, const ThemePalette& colors, float width, float height)> draw;
    std::function<void(const std::string& id)> pick;
    std::string addName;
    std::function<void(const InputArea::PointerData&)> add;
  };
  [[nodiscard]] std::unique_ptr<Node> themeGrid(const ThemeGrid& themes, float scale, float width);

private:
  // The tile that adds a choice: a plus on a plain swatch.
  [[nodiscard]] static std::unique_ptr<Node> addTile(std::string_view name, float scale, float tileW, float tileH,
                                                     std::function<void(const InputArea::PointerData&)> pick);
  // A grid of tiles laid out in rows of `perRow` (`rows` of them, the last may be short).
  struct TileGrid {
    float width = 0.0F;
    float tileW = 0.0F;
    float tileH = 0.0F;
    std::size_t perRow = 1;
    std::size_t rows = 1;
    float gap = 0.0F;    // between tiles of a row
    float rowGap = 0.0F; // between rows
  };
  // Puts the selection ring over the grid: one node, so a new pick moves it from the old tile (P1 lens travel).
  // `selected` is the tile's index in reading order; nullopt draws no ring.
  [[nodiscard]] std::unique_ptr<Node> withSelectionRing(std::unique_ptr<Node> grid, const TileGrid& layout,
                                                        std::optional<std::size_t> selected, float scale);

  // How the column's new content replaces the old (rulebook P12 page slide, P13 content fade).
  enum class Transition : std::uint8_t { None, Fade, Forward, Back };

  [[nodiscard]] std::unique_ptr<Node> buildColumn(float width, float height);
  void setQuery(std::string query);
  void refill(Transition transition);

  AppWindow& m_window;
  Config m_config;
  std::string m_pane = kMain;
  std::string m_query;
  Input* m_search = nullptr;
  ScrollViewState m_scroll;
  // refill() swaps the content of both slots; the search field above the column keeps its focus.
  SlideSlot* m_previewSlot = nullptr;
  SlideSlot* m_slot = nullptr;
  std::string m_previewKey; // what the preview shows
  std::optional<std::pair<float, float>> m_ringAt; // the selection ring's last place in the tile grid
  float m_previewWidth = 0.0F;
  float m_previewHeight = 0.0F;
  float m_slotWidth = 0.0F;
  float m_slotHeight = 0.0F;
  bool m_refillQueued = false;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
