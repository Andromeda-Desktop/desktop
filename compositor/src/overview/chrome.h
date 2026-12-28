#pragma once

#include <cmath>

#include "core/animation.h"
#include "overview/style.h"
#include "scene/glass_panel.h"
#include "scene/grow_motion.h"
#include "scene/selection_lens.h"
#include "scene/text_buffer.h"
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

typedef struct _cairo cairo_t;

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
    int radius = 0; // the card's corner, as drawn this frame
    CardKind kind = CardKind::Thumb;
    bool shown = false;
    bool empty = false;   // holds no window: the card reads "No windows"
    float opacity = 1.0F; // the card's own fade (Deck cards far from the chosen one)
    float ring = 1.0F;    // what the current workspace's ring keeps beside an enlarged Grid desktop over it
    float lift = 0.0F;    // Grid: how far it is enlarged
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
    float plusAlpha = 1.0F; // Grid: the + fades under an enlarged desktop, and takes no press below kPlusHitAlpha
    float appearAlpha = 1.0F; // the surrounding overview content's appear spring
    float filterAlpha = 0.0F; // the filter field's own fade: 0 with no filter typed
    wlr_box output{}; // layout coordinates
    wlr_box usable{}; // layout coordinates
    double scale = 1; // the output's scale (rasterScale), which text and symbols are drawn at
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

  // The corner of the new-workspace target, and the logical size of the app icon in a title capsule.
  [[nodiscard]] int plusRadius(double ui);
  [[nodiscard]] int titleIconSize(double ui);

  // The overview's labels and targets on one output: workspace names, the filter
  // field, the new-workspace target and the window title capsules. Text renders once
  // per change of text or scale; every frame after that only moves and fades nodes. The nodes live under `parent`
  // and are freed by its scene-tree teardown, never by this class.
  // What the pointer brings and takes away moves on its own springs between updates: titles and close buttons fade
  // (rulebook P3), menus Grow and Return (P10).
  class Chrome {
  public:
    Chrome(wlr_scene_tree* parent, Output* output);
    ~Chrome();
    Chrome(const Chrome&) = delete;
    Chrome& operator=(const Chrome&) = delete;

    void update(const ChromeFrame& frame);
    // Advances the chrome's own springs and draws what moved; returns whether more frames are needed.
    bool tick(double nowMsec);
    [[nodiscard]] bool animating() const;
    // Keeps the chrome above cards created after it.
    void raise();
    [[nodiscard]] wlr_scene_tree* tree() const { return m_tree; }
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
      ShownImage iconImage;             // locks it: `key` holds its address, which no other icon may take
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
    // A window's title capsule, or one face of its close button, with what tick() needs to draw it again.
    struct Title {
      Label label;
      AnimatedValue level;
      int x = 0;
      int y = 0;
      float alpha = 0.0F; // the overview's own opacity, times `level`
    };
    struct CloseButton {
      Label idle;
      Label hot; // under the pointer: danger, white mark; it crosses over `idle`
      AnimatedValue level;
      AnimatedValue heat;
      wlr_box box{};
      float alpha = 0.0F;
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
      int radius = 0;
      int ringWidth = 0;
      std::array<float, 4> fillColor{};
      std::array<float, 4> ringColor{};
      float alpha = -1.0F;
    };
    // Which menu a panel shows: the arrangement menu of workspace `x`, or the window menu opened at (x, y).
    struct MenuId {
      bool window = false;
      int x = 0;
      int y = 0;
      bool operator==(const MenuId&) const = default;
    };
    struct MenuItem {
      std::string text;
      std::string description{}; // a second, smaller line; empty: none
      int art = -1; // the row of the arrangement drawings beside the text; -1: none
      bool current = false; // the choice in effect: a check mark after the text
      bool danger = false; // a destructive action: a red symbol before the text
    };
    struct MenuContent {
      MenuId id;
      wlr_box box{};     // layout coordinates
      double anchorX = 0; // the point it grows from
      double anchorY = 0;
      int hovered = -1;
      int itemHeight = 0;
      std::string header; // empty: none
      std::vector<MenuItem> items{};
      bool symbols = false; // some row has a symbol: every text leaves room for one
    };
    // One menu on its own glass. Its parts are kept at rest, relative to the box, and drawn through `grow`, so the
    // last content Returns after its owner closed it.
    struct MenuPanel {
      struct Text {
        Label label;
        int x = 0;
        int y = 0;
      };
      struct Block {
        wlr_scene_rect* rect = nullptr;
        wlr_box box{};
        float alpha = 0.0F;
      };
      struct Symbol {
        wlr_scene_buffer* node = nullptr;
        wlr_box box{};
      };
      MenuId id;
      wlr_scene_tree* tree = nullptr;
      std::unique_ptr<GlassPanel> glass;
      std::unique_ptr<SelectionLens> lens;
      GrowMotion grow;
      AnimatedValue lensLevel;
      wlr_box box{};
      MenuContent content; // the last fill, drawn again when the glass finds its ink after the menu opened
      std::vector<Text> texts;
      size_t textCount = 0;
      std::vector<Block> blocks;
      size_t blockCount = 0;
      std::vector<Symbol> symbols;
      size_t symbolCount = 0;
      std::vector<wlr_box> rows; // layout coordinates
    };

    // `parent` null: the chrome's own tree.
    void setLabel(
        Label& label, const std::string& markup, const LabelStyle& style, double scale, wlr_scene_tree* parent = nullptr
    );
    void placeLabel(Label& label, int x, int y, float alpha);
    void drawTitle(Title& title);
    void drawClose(CloseButton& button);
    void updateCloseButtons(const ChromeFrame& frame);
    void updateMenus(const ChromeFrame& frame);
    [[nodiscard]] std::optional<MenuContent> arrangementMenu(const ChromeFrame& frame) const;
    [[nodiscard]] std::optional<MenuContent> windowMenu(const ChromeFrame& frame) const;
    // The panel that shows `id` already, else a free one.
    [[nodiscard]] MenuPanel& panelFor(const MenuId& id);
    void fillMenu(MenuPanel& panel, MenuContent content, double scale);
    void drawMenu(MenuPanel& panel);
    [[nodiscard]] int rowAt(bool window, double lx, double ly) const;
    [[nodiscard]] bool menuHolds(bool window, double lx, double ly) const;
    void ensureFrame(Frame& frame);
    void placeFrame(
        Frame& frame, const wlr_box& box, int radius, int ringWidth, const std::array<float, 4>& fill,
        const std::array<float, 4>& ring, float alpha
    );

    wlr_scene_tree* m_tree = nullptr;
    Output* m_output = nullptr;
    std::vector<Label> m_names;
    Label m_filter;
    std::string m_shownFilter; // the last non-empty filter: the field shows it while it fades out
    std::unique_ptr<GlassPanel> m_filterGlass; // under every label: created first in the chrome tree
    double m_ui = 1; // ChromeFrame::ui of the last update
    // A design size in logical px at the current ui_scale.
    [[nodiscard]] int u(double px) const { return static_cast<int>(std::lround(px * m_ui)); }
    // A drawn symbol, kept until its size or colour changes.
    struct Icon {
      wlr_buffer* buffer = nullptr;
      int px = 0;
      std::array<float, 4> color{};
      void fit(void (*draw)(cairo_t*), int newPx, const std::array<float, 4>& newColor);
    };
    Icon m_searchIcon; // filter field glyph
    Icon m_dangerIcon; // before a destructive menu row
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
    Frame m_current; // ink ring around the shown workspace's thumb, row or tile
    Frame m_lifted;  // Grid: a fainter ring around the enlarged desktop
    std::unordered_map<const void*, Title> m_titles;
    std::unordered_map<const void*, CloseButton> m_closeButtons; // the hovered card's, and those fading out
    const void* m_closeKey = nullptr; // the window whose button takes a click
    wlr_box m_closeBox{};
    std::vector<std::pair<size_t, wlr_box>> m_chips; // workspace index, chip box
    std::array<MenuPanel, 2> m_menuPanels; // one opens while the other Returns
    MenuPanel* m_openMenu = nullptr;
    bool m_plusInteractive = false;
    std::optional<wlr_box> m_nameBox; // the shown workspace's name
    Frame m_nameRing; // accent ring around that name while it is renamed
  };

} // namespace andromeda::ov
