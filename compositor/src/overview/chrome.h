#pragma once

#include <cmath>

#include "overview/style.h"
#include "scene/glass_panel.h"
#include "wlr.h"

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <wlr/util/box.h>

struct wlr_buffer;
struct wlr_scene_border;
struct wlr_scene_buffer;
struct wlr_scene_rect;
struct wlr_scene_tree;

namespace andromeda::ov {

  // One workspace as the chrome labels it: its name, the arrangement chip text and its drawn card.
  struct ChromeWorkspace {
    std::string_view name;
    std::string_view arrangement;
    wlr_box card{}; // layout coordinates, as drawn this frame
    CardKind kind = CardKind::Thumb;
    bool shown = false;
    bool empty = false;   // holds no window: the card reads "No windows"
    float opacity = 1.0F; // the card's own fade (Deck cards far from the chosen one)
  };

  // One window card as drawn this frame.
  struct ChromeWindow {
    const void* key = nullptr;
    std::string_view title;
    wlr_buffer* icon = nullptr; // app icon at the capsule's device-pixel size; null: title only
    wlr_box box{}; // the visible part of the card, layout coordinates
    // The workspace card holding it, which its capsule stays inside; empty for the main area's windows, whose capsule
    // sits under the card down to the usable bottom.
    std::optional<wlr_box> within;
    float opacity = 1.0F;
    bool selected = false;
    bool dragged = false;
  };

  // The Deck's new-desktop card, seen through the same perspective as the workspace cards: the card (lengths in card
  // px, `card.homography` in layout coordinates) and its "+" glyph, a quad of logical px centred on it. `width` and
  // `height` are the flat card's size in layout px, the scale the glyph keeps while the card foreshortens.
  struct ChromePlusCard {
    wlr_scene_buffer_perspective card{};
    float width = 0.0F;
    float height = 0.0F;
    float opacity = 1.0F;
    wlr_box flat{}; // the card as if it faced the viewer, layout coordinates: the name sits under it
  };

  // Rows of the arrangement menu, top to bottom.
  inline constexpr int kMenuRows = 4; // Free, Scrolling, Split, Main + Stack

  // The arrangement menu, open under a workspace's chip. Rows are indices into kMenuRows; -1 is none.
  struct ChromeMenu {
    size_t workspace = 0;
    int hovered = -1;
    int current = -1;
  };

  // The window menu, open at the pointer over a window card (right-click). Rows from `dangerFrom` on are destructive.
  struct ChromeWindowMenu {
    int x = 0; // layout coordinates of the press
    int y = 0;
    std::span<const std::string> rows;
    int hovered = -1;
    int dangerFrom = -1;
  };

  struct ChromeFrame {
    Style style = Style::Spaces;
    double progress = 0;
    float thumbAlpha = 1.0F; // every part of the workspace preview strip shares this opacity
    float appearAlpha = 1.0F; // the surrounding overview content's appear spring
    float filterAlpha = 0.0F; // the filter field's own fade: 0 with no filter typed
    wlr_box output{}; // layout coordinates
    wlr_box usable{}; // layout coordinates
    double scale = 1; // device-pixel scale text renders at
    double ui = 1;    // the shell's ui_scale: every chrome size and font is in logical px times this
    const Placement* placement = nullptr;
    std::optional<ChromePlusCard> plusCard; // Deck only
    size_t current = 0;                     // the chosen workspace
    std::span<const ChromeWorkspace> workspaces;
    std::span<const ChromeWindow> windows;
    bool titlesAlways = true;
    std::string_view filter;
    bool noMatch = false; // the filter matches no window of the chosen workspace
    const void* hovered = nullptr; // the window card under the pointer; it shows its title and close button
    bool closeHovered = false;     // the pointer is on that close button
    std::optional<ChromeMenu> menu;
    std::optional<ChromeWindowMenu> windowMenu;
    std::optional<std::string_view> renaming; // the shown workspace's name being typed (F2), drawn as a text field
  };

  // The overview's labels and targets on one output: workspace names, the filter
  // field, the new-workspace target and the window title capsules. Text renders once
  // per change of text or scale; every frame after that only moves and fades nodes. The nodes live under `parent`
  // and are freed by its scene-tree teardown, never by this class.
  class Chrome {
  public:
    explicit Chrome(wlr_scene_tree* parent);
    ~Chrome();
    Chrome(const Chrome&) = delete;
    Chrome& operator=(const Chrome&) = delete;

    void update(const ChromeFrame& frame);
    // Keeps the chrome above cards created after it.
    void raise();
    // The window whose close button holds the layout point, as drawn by the last update; null when none does.
    [[nodiscard]] const void* closeAt(double lx, double ly) const;
    // Drops the close button of a window whose card is gone, so a later window at its address cannot inherit it.
    void forgetClose(const void* key) {
      if (m_closeKey == key) {
        m_closeKey = nullptr;
      }
    }
    // The workspace whose arrangement chip holds the layout point, as drawn by the last update.
    [[nodiscard]] std::optional<size_t> chipAt(double lx, double ly) const;
    // The open menu's row under the point, or -1; menuContains covers its whole panel.
    [[nodiscard]] int menuRowAt(double lx, double ly) const;
    [[nodiscard]] bool menuContains(double lx, double ly) const;
    // The same for the window menu.
    [[nodiscard]] int windowMenuRowAt(double lx, double ly) const;
    [[nodiscard]] bool windowMenuContains(double lx, double ly) const;
    // True when the point is on the + target past the workspace cards.
    [[nodiscard]] bool plusAt(double lx, double ly) const;
    // True when the point is on the shown workspace's name.
    [[nodiscard]] bool nameAt(double lx, double ly) const;

  private:
    // Text over an optional rounded capsule.
    struct Label {
      wlr_scene_tree* tree = nullptr;
      wlr_scene_rect* fill = nullptr;
      wlr_scene_buffer* text = nullptr;
      wlr_scene_buffer* icon = nullptr; // leading icon inside the capsule
      std::string key; // markup, font, scale and box the buffer was rendered for
      int textMax = 0; // text width limit the buffer was rendered for
      int width = 0;   // capsule (or text) size
      int height = 0;
      int textWidth = 0;
      int textHeight = 0;
      std::array<float, 4> color{};
      float alpha = -1.0F;
      bool used = false;
    };
    struct LabelStyle {
      std::string_view font;
      int padX = 0;
      int height = 0; // 0: the text's own height, no capsule
      int maxWidth = 400;
      int width = 0; // a fixed capsule width with the text at padX; 0 fits the capsule to the text
      std::array<float, 4> fill{};
      bool wrap = false; // wrap at maxWidth instead of one ellipsized line
      wlr_buffer* icon = nullptr; // drawn iconSize square before the text
      int iconSize = 0;
    };
    // A rounded rect with a ring, sized only when its box changes.
    struct Frame {
      wlr_scene_tree* tree = nullptr;
      wlr_scene_rect* fill = nullptr;
      wlr_scene_border* ring = nullptr;
      wlr_box box{};
      float alpha = -1.0F;
    };

    void setLabel(Label& label, const std::string& markup, const LabelStyle& style, double scale);
    void placeLabel(Label& label, int x, int y, float alpha);
    void ensureFrame(Frame& frame);
    void placeFrame(
        Frame& frame, const wlr_box& box, int radius, int ringWidth, const std::array<float, 4>& fill,
        const std::array<float, 4>& ring, float alpha
    );

    wlr_scene_tree* m_tree = nullptr;
    std::vector<Label> m_names;
    Label m_filter;
    std::string m_shownFilter; // the last non-empty filter: the field shows it while it fades out
    std::unique_ptr<GlassPanel> m_filterGlass; // under every label: created first in the chrome tree
    double m_ui = 1; // ChromeFrame::ui of the last update
    // A design size in logical px at the current ui_scale.
    [[nodiscard]] int u(double px) const { return static_cast<int>(std::lround(px * m_ui)); }
    wlr_buffer* m_searchIcon = nullptr; // filter field glyph, drawn at m_searchIconPx in m_searchIconColor
    int m_searchIconPx = 0;
    std::array<float, 4> m_searchIconColor{};
    Label m_noMatch;
    std::vector<Label> m_empties; // one per workspace card
    std::vector<std::unique_ptr<GlassPanel>> m_emptyGlass; // the island glass under each m_empties capsule
    Label m_plusMark;
    Frame m_plus;
    // The Deck's new-desktop card: a one-pixel fill seen through a perspective, its glyph, and its name under it.
    void placePlusCard(
        const ChromePlusCard& card, const std::array<float, 4>& fill, const std::array<float, 4>& ink, double scale
    );
    void hidePlusCard();
    wlr_scene_buffer* m_plusFace = nullptr;
    wlr_buffer* m_plusFill = nullptr;
    std::array<float, 4> m_plusFillColor{};
    Label m_plusGlyph;
    Label m_plusName;
    std::optional<wlr_box> m_plusBox; // where the + target is hit, as drawn by the last update
    Frame m_current;                  // ink ring around the shown workspace's thumb, row or tile
    std::unordered_map<const void*, Label> m_titles;
    Label m_close;
    Label m_closeHot; // the same button under the pointer: red, white mark
    const void* m_closeKey = nullptr;
    wlr_box m_closeBox{};
    std::vector<std::pair<size_t, wlr_box>> m_chips; // workspace index, chip box
    Frame m_menu;
    Frame m_menuHover;
    Label m_menuHead;
    std::array<Label, kMenuRows> m_menuLabels;
    std::array<std::array<Frame, 4>, kMenuRows> m_menuArt; // each row's drawing, up to four blocks
    std::array<wlr_box, kMenuRows> m_menuRowBoxes{};
    std::optional<wlr_box> m_menuBox;
    Frame m_windowMenu;
    Frame m_windowMenuHover;
    std::vector<Label> m_windowMenuLabels;
    std::vector<wlr_box> m_windowMenuRows;
    std::optional<wlr_box> m_windowMenuBox;
    bool m_plusInteractive = false;
    std::optional<wlr_box> m_nameBox; // the shown workspace's name
    Frame m_nameRing; // accent ring around that name while it is renamed
  };

} // namespace andromeda::ov
