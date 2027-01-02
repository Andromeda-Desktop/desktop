#pragma once

#include "core/timer_manager.h"
#include "document_model.h"
#include "helper_client.h"
#include "render/scene/input_area.h"
#include "sheet_lines.h"
#include "ui/controls/multi_click.h"
#include "ui/controls/scroll_motion.h"
#include "ui/palette.h"

#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

class AppWindow;
class Box;
class Flex;
class Image;
class Input;
class Label;
class Node;
class Scrollbar;
struct KeyboardEvent;

namespace viewer {

  // An Excel file in the window: the grid with its headings, the line that shows what is in the cell, and the sheets
  // below. The helper holds the workbook and what is chosen in it, and draws the parts of a sheet; this side places
  // them, takes the pointer and the keys, and has the editor.
  class SheetView {
  public:
    struct Looks {
      bool bold = false;
      bool italic = false;
      bool underline = false;
      bool strike = false;
      bool wrap = false;
      bool merged = false;
      float size = 11.0F;
      std::string font;
      std::string side;
      std::string upright;
      std::string format;
      std::optional<std::uint32_t> color;
      std::optional<std::uint32_t> fill;
      bool operator==(const Looks&) const = default;
    };
    struct Host {
      AppWindow* window = nullptr;
      std::function<preview::HelperClient*()> helper;
      // A change, as JSON that OP_SHEET_CHANGE takes; `done` runs when it is made or refused.
      std::function<void(std::string body, std::function<void(bool made)> done)> change;
      std::function<void(bool again)> history;
      std::function<void(const std::string& words)> say; // why something was not done
      std::function<void()> changed;                     // what the window shows around it
      std::function<void(const std::string& address)> follow;
      std::function<std::uint32_t()> paper; // 0xRRGGBB
    };
    explicit SheetView(Host host);
    ~SheetView();
    SheetView(const SheetView&) = delete;
    SheetView& operator=(const SheetView&) = delete;

    [[nodiscard]] std::unique_ptr<Node> build(float width, float height);
    void forget();
    void start();     // the workbook is open
    void changedBy(); // the workbook changed, in whatever way
    void repaint();   // on another paper
    [[nodiscard]] bool onKey(const KeyboardEvent& event);

    void copy(bool cut = false);
    void paste();
    void selectAll();
    void zoomBy(int steps);
    void setZoom(float zoom);
    [[nodiscard]] float zoom() const { return m_zoom; }
    [[nodiscard]] bool editing() const { return m_edit != Edit::None; }
    // Ends the editor, as Enter does without the step down.
    void finish();
    // A command of the engine on what is chosen.
    void run(const std::string& command, const std::string& with = "{}");
    [[nodiscard]] const Looks& looks() const { return m_looks; }

  private:
    class Pane;
    static constexpr std::uint32_t kTileWide = 1024;
    static constexpr std::uint32_t kTileTall = 512;
    enum class Edit : std::uint8_t { None, Type, Place }; // arrows end it, or move the caret
    struct Sheet {
      std::string name;
      bool hidden = false;
      std::optional<std::uint32_t> color;
      std::uint32_t frozenRows = 0;
      std::uint32_t frozenColumns = 0;
      bool headings = true;
      std::uint32_t lastRow = 0;
      std::uint32_t lastColumn = 0;
      bool guarded = false;
    };
    struct Tile {
      std::uint64_t turn = 0;  // of what it shows
      std::uint64_t asked = 0; // of what is on its way
      std::vector<std::uint8_t> pixels;
      std::uint32_t wide = 0;
      std::uint32_t tall = 0;
      Image* node = nullptr;
    };
    // The part of the grid: 1 right of the frozen columns, 2 below the frozen rows; then which tile of it.
    using Key = std::tuple<int, std::uint32_t, std::uint32_t>;
    struct Place {
      double x = 0.0;
      double y = 0.0;
    };
    // What a press took hold of.
    enum class Hold : std::uint8_t { None, Cells, Columns, Rows, Width, Height, Fill };

    void ask(nlohmann::json commands, bool reveal = false);
    void askNext();
    void getReady();
    void take(const preview::HelperReply& reply, bool reveal);
    void askLines();
    void askTiles();
    void goTo(std::size_t sheet);
    void select(const sheet::Range& range, sheet::Cell active, bool more = false);
    void move(int rows, int columns, bool extend, bool jump);
    void step(bool forward, bool across);
    void reveal(sheet::Cell cell, bool glide = true);
    [[nodiscard]] nlohmann::json at() const;
    void change(nlohmann::json commands, std::optional<std::string> typed = std::nullopt);
    void change(const std::string& command, nlohmann::json with);

    void lay(Renderer& renderer, float width, float height);
    void placeTiles(Renderer& renderer);
    void placeHeadings();
    void placeMarks();
    void placeEditor(Renderer& renderer);
    void fillBottom();
    void syncBar();
    void dirty();
    [[nodiscard]] double scale() const;  // device px of a pixel of the sheet
    [[nodiscard]] double pixel() const;  // device px of a px
    [[nodiscard]] double column(std::uint32_t c) const; // device px from the start of the sheet
    [[nodiscard]] double row(std::uint32_t r) const;
    [[nodiscard]] double scrolledX() const;
    [[nodiscard]] double scrolledY() const;
    // Device px from the corner of the grid, for a place on the sheet.
    [[nodiscard]] float shownX(double x, bool scrolled) const;
    [[nodiscard]] float shownY(double y, bool scrolled) const;
    [[nodiscard]] std::optional<RectF> shown(const sheet::Range& range, int part) const; // px in the part
    [[nodiscard]] sheet::Cell cellAt(float x, float y) const;
    [[nodiscard]] Hold holdAt(float x, float y, std::uint32_t& line) const;
    [[nodiscard]] const sheet::Layout* layout() const;
    [[nodiscard]] const Sheet* current() const;

    void onPress(const InputArea::PointerData& data);
    void onMotion(const InputArea::PointerData& data);
    void onRelease();
    void drag(float x, float y);
    [[nodiscard]] bool onAxis(const InputArea::PointerData& data);
    [[nodiscard]] bool key(std::uint32_t sym, std::uint32_t modifiers);
    void begin(Edit how, std::optional<std::string> text);
    void commit(int rows, int columns, bool everywhere = false);
    void cancel();
    void typed(const std::string& text);
    void focus();

    Host m_host;
    // What the helper last said.
    std::vector<Sheet> m_sheets;
    std::size_t m_sheet = 0;
    std::uint64_t m_turn = 0;
    std::uint64_t m_lines = 0;
    sheet::Cell m_active;
    std::vector<sheet::Range> m_chosen;
    std::string m_text;
    std::string m_sum;
    Looks m_looks;
    bool m_formula = false;
    struct Mark {
      std::size_t sheet = 0;
      sheet::Range range;
    };
    std::optional<Mark> m_mark; // what was copied
    std::map<std::size_t, std::pair<std::uint64_t, sheet::Layout>> m_layouts;
    std::optional<std::pair<std::size_t, std::uint64_t>> m_linesAsked;
    bool m_known = false;
    std::deque<std::pair<std::string, bool>> m_asks;
    bool m_asking = false;
    bool m_ready = false;
    int m_changing = 0;

    std::map<Key, Tile> m_tiles;
    int m_drawing = 0;
    std::uint64_t m_run = 0; // goes up when tiles on their way are of something else
    std::vector<Key> m_wanted;

    float m_zoom = 1.0F;
    std::map<std::size_t, std::pair<float, float>> m_places; // where each sheet was left
    Pane* m_pane = nullptr;
    std::unique_ptr<ScrollMotion> m_h;
    std::unique_ptr<ScrollMotion> m_v;
    Node* m_parts[4] = {};
    Node* m_marks[4] = {};
    Node* m_columnHeads[2] = {};
    Node* m_rowHeads[2] = {};
    Box* m_corner = nullptr;
    Box* m_freezeX = nullptr;
    Box* m_freezeY = nullptr;
    Scrollbar* m_bars[2] = {};
    Box* m_card = nullptr;
    Input* m_editor = nullptr;
    Input* m_name = nullptr;
    Input* m_bar = nullptr;
    Flex* m_tabs = nullptr;
    Label* m_sumLabel = nullptr;
    Label* m_zoomLabel = nullptr;
    float m_width = 0.0F; // of the grid with its headings
    float m_height = 0.0F;
    float m_headWide = 0.0F;
    float m_headTall = 0.0F;
    double m_frozenX = 0.0; // device px
    double m_frozenY = 0.0;
    std::optional<std::pair<sheet::Cell, bool>> m_reveal;
    bool m_laying = false;

    Edit m_edit = Edit::None;
    bool m_setting = false; // the editor's text is set, not typed
    bool m_inBar = false;
    std::optional<std::uint32_t> m_tabStart;

    Hold m_hold = Hold::None;
    std::uint32_t m_heldLine = 0;
    sheet::Cell m_from;
    sheet::Range m_fillFrom;
    std::optional<sheet::Range> m_fillTo;
    std::pair<float, float> m_pointer;
    float m_grip = 0.0F;
    std::optional<float> m_sized; // the width or height a drag gives, in pixels of the sheet
    Timer m_edge;
    MultiClick m_clicks;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
