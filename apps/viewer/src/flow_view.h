#pragma once

#include "flowing_text.h"
#include "helper_client.h"

#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

class AppWindow;
class Node;
class ScrollView;

namespace viewer {

  class PictureNode;

  // The document as text that fits the window, one page after the other: headings, paragraphs and lists in one column,
  // tables and pictures as the page has them. Pages are read as they come near the view.
  class FlowView {
  public:
    // Words that stand on a colour.
    struct Tint {
      std::vector<RectF> areas; // points of the page as it shows
      std::string what;         // only this within them
      ColorSpec color;
      float opacity = 1.0F;
      float line = 0.0F; // a line through them instead, this far down
      bool over = false; // in place of what it is on
    };
    struct Place {
      std::size_t page = 0;
      RectF area; // points of the file
    };
    struct Host {
      AppWindow* window = nullptr;
      std::function<preview::HelperClient*()> helper;
      std::function<std::size_t()> pages;
      std::function<PageSize(std::size_t page)> size;                      // of the page as it shows
      std::function<RectF(std::size_t page, const RectF& area)> shown;     // from the file to the page as it shows
      std::function<std::uint32_t(std::size_t page)> turned;               // the page as the helper is asked to draw it
      std::function<TextureHandle(std::size_t page)> picture;              // one there is of the whole page as it shows
      std::function<ColorSpec()> paper;
      std::function<ColorSpec()> ink;
      std::function<Color()> link; // the ink of a link
      std::function<std::vector<Tint>(std::size_t page)> tints;
      std::function<void(std::size_t page)> near;                          // it is about to show
      std::function<bool(std::size_t page, float x, float y)> isLink;      // a point of the page as it shows
      std::function<void(std::size_t page, float x, float y)> follow;
      std::function<void(const Place& place)> onPage;                      // shows it as the page has it
      std::function<void(const Place& place, float sceneX, float sceneY)> menu;
      std::function<void()> selected; // other words are chosen, or none
      std::function<bool(const InputArea::PointerData&)> wheel; // true: it is not for scrolling
      std::function<void()> scrolled;
    };
    explicit FlowView(Host host);
    ~FlowView();
    FlowView(const FlowView&) = delete;
    FlowView& operator=(const FlowView&) = delete;

    // `above`: the view goes on below what stands above this height of the page, in points of the file.
    void start(std::size_t page, float above, std::size_t block = 0);
    [[nodiscard]] std::unique_ptr<Node> build(float below); // `below`: what the bar covers
    void forget();                                          // the nodes
    // Reads what the view would begin with at this page, before it is built: `ready` when it is there.
    void read(std::size_t page, std::function<void()> ready);
    [[nodiscard]] bool known(std::size_t page) const;
    void changed();                                         // the pages have other words, another order or another look
    void repaint();                                         // the tints are others
    void relook();                                          // so are the links or the colours
    void giveBack(Renderer& renderer, std::span<const TextureHandle> gone); // pictures of pages that are about to go

    [[nodiscard]] std::size_t page() const { return m_at.page; }
    [[nodiscard]] std::size_t block() const { return m_at.row; }
    [[nodiscard]] Place top() const; // what the view begins with
    void show(const Place& place, bool always); // `always`: also when it is in view already
    [[nodiscard]] bool inView(const Place& place) const;
    void turnScreen(int screens);
    void toEnd(bool last);

    // Steps from the usual size of the letters.
    void setSize(int step);
    [[nodiscard]] static float factor(int step);
    static constexpr int kSmallest = -3;
    static constexpr int kLargest = 6;

    [[nodiscard]] std::string selected() const;
    void selectPage(); // the words of the page the view is on
    bool clearSelection();
    [[nodiscard]] bool selecting() const { return m_selecting; }
    // Where the chosen words stand, page by page, in points of the page as it shows.
    [[nodiscard]] std::map<std::size_t, std::vector<RectF>> selectedAreas() const;

  private:
    class Pane;
    class Canvas;
    struct Row {
      flowing::Block block;
      bool first = false; // of its page
      float y = 0.0F;     // from the top of its page
      float height = 0.0F;
      float indent = 0.0F;
      float from = 0.0F; // where its widest line begins: not at the left for text that runs from right to left
      std::vector<std::size_t> bytes; // where a caret can stand, and
      std::vector<TextCursorStop> stops;
      std::vector<std::uint8_t> pixels; // of a figure
      std::uint32_t pixelsWide = 0;
      std::uint32_t pixelsHigh = 0;
      std::uint32_t asked = 0; // the width its page had when it was asked for
    };
    struct Page {
      enum class State : std::uint8_t { Unread, Asked, Ready };
      State state = State::Unread;
      bool measured = false;
      float top = 0.0F;
      float height = 0.0F;
      std::vector<Row> rows;
    };
    struct At {
      std::size_t page = 0;
      std::size_t row = 0;
      float down = 0.0F;  // of the height of the row, or
      bool whole = false; // of that of the page, which is not read yet
    };
    struct Caret {
      std::size_t page = 0;
      std::size_t row = 0;
      std::size_t byte = 0;
      auto operator<=>(const Caret&) const = default;
    };
    struct Goal {
      std::size_t page = 0;
      std::optional<RectF> area; // points of the file
      std::optional<std::size_t> row;
      float down = 0.0F;  // of that row
      float above = 0.0F; // or below this height of the page
      bool end = false; // of the page
      bool glide = false;
    };
    struct Shown {
      Node* node = nullptr;
      Node* tints = nullptr;
    };
    using Key = std::pair<std::size_t, std::size_t>;

    void lay(Renderer& renderer, float width, float height);
    void measure(Renderer& renderer, std::size_t page);
    void ask(std::size_t page);
    void askNear();
    void askFigure(std::size_t page, std::size_t row);
    [[nodiscard]] static PictureNode& figure(const Shown& shown);
    [[nodiscard]] std::unique_ptr<Node> buildRow(Renderer& renderer, std::size_t page, std::size_t row);
    void paint(Renderer& renderer, std::size_t page, std::size_t row, Node& layer);
    void needStops(Renderer& renderer, Row& row);
    [[nodiscard]] TextFont font(const Row& row) const;
    [[nodiscard]] float letters(const flowing::Block& block) const; // their size
    [[nodiscard]] float gap(const flowing::Block* before, const flowing::Block& block) const;
    [[nodiscard]] std::vector<RectF> boxes(const Row& row, std::size_t from, std::size_t to) const;
    [[nodiscard]] std::optional<Key> rowAt(float y) const;
    [[nodiscard]] std::optional<Caret> caretAt(float x, float y) const;
    [[nodiscard]] const spoken::Word* wordAt(const Caret& caret) const;
    // The row that shows a place, and its bytes.
    [[nodiscard]] std::optional<std::pair<Key, std::pair<std::size_t, std::size_t>>> find(const Place& place) const;
    void keepPlace(float offset);
    void dirty();
    void onPress(const InputArea::PointerData& data);
    void onMotion(const InputArea::PointerData& data);
    void selectTo(float x, float y);
    void followPointer(); // the text moved under a pointer that may be still
    [[nodiscard]] static TextAlign alignOf(const flowing::Block& block);

    Host m_host;
    std::vector<Page> m_pages;
    std::map<Key, Shown> m_shown;
    Pane* m_pane = nullptr;
    ScrollView* m_scroll = nullptr;
    Canvas* m_canvas = nullptr;
    Node* m_sheet = nullptr;
    float m_below = 0.0F;
    float m_width = 0.0F;  // of the column
    float m_left = 0.0F;   // where it begins
    float m_margin = 0.0F; // beside it, on the paper
    float m_em = 0.0F;
    float m_viewHeight = 0.0F;
    float m_total = 0.0F;
    std::pair<float, float> m_laid; // what has nodes
    std::uint64_t m_metrics = 0;
    float m_textScale = 1.0F;
    int m_size = 0;
    float m_placed = -1e6F; // where lay() sent the view
    int m_asking = 0;
    bool m_laying = false;
    bool m_repaint = false;
    At m_at;
    std::optional<Goal> m_goal;
    std::function<void()> m_read; // what read() was given, until then
    std::size_t m_reading = 0;    // its page
    std::optional<Caret> m_from; // the selection
    std::optional<Caret> m_to;
    bool m_selecting = false;
    bool m_moved = false;
    std::uint32_t m_pressTime = 0;
    std::pair<float, float> m_pressed;
    std::pair<float, float> m_pointer; // scene, while selecting
    float m_pressSceneY = 0.0F;
    ScrollView::DragHover m_edge;
    std::uint64_t m_run = 0; // goes up when the answers under way are out of date
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
