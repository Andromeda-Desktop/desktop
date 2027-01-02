#pragma once

#include "document_model.h"
#include "page_order.h"
#include "page_pictures.h"
#include "render/scene/input_area.h"
#include "ui/controls/scroll_view.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

class AppLoop;
class AppWindow;
class Box;
class Image;
class Label;
class Node;
class Renderer;
struct KeyboardEvent;

namespace viewer {

  // Pages as pictures in rows, some of them chosen, that can be dragged. Only the rows in view have nodes.
  class PageGrid {
  public:
    enum class Drag : std::uint8_t { Begin, Move, Drop, Cancel };
    struct Host {
      AppLoop* loop = nullptr;
      AppWindow* window = nullptr;
      std::function<PageSize(std::size_t page)> size; // in points
      std::function<ColorSpec()> paper;               // under a page that is not drawn yet; white without it
      std::function<void()> chosen;                   // another choice
      std::function<void(std::size_t page)> open;     // a double click or Return
      std::function<void(float x, float y)> menu;     // a right click, on the chosen pages; in the scene
      std::function<void(Drag phase, float x, float y)> drag;
    };
    explicit PageGrid(Host host);
    ~PageGrid();

    // Another document, or none.
    void start(preview::HelperClient* helper, std::size_t count);
    [[nodiscard]] std::size_t count() const noexcept { return m_chosen.size(); }
    [[nodiscard]] PagePictures& pictures() noexcept { return m_pictures; }
    // `below`: room at the end for what floats over it.
    [[nodiscard]] std::unique_ptr<Node> build(float width, float height, float below);
    void forget(); // its nodes are about to go
    // The width of a page's cell in logical px.
    void setCell(float width);
    [[nodiscard]] float cell() const noexcept { return m_cell; }

    [[nodiscard]] std::vector<std::size_t> chosen() const;
    [[nodiscard]] std::size_t chosenCount() const;
    void choose(const std::vector<std::size_t>& pages);
    void chooseAll();
    // The page the keys are at.
    [[nodiscard]] std::size_t current() const noexcept { return m_current; }
    void setCurrent(std::size_t page) { m_current = page; }
    [[nodiscard]] bool onKey(const KeyboardEvent& event);
    void reveal(std::size_t page);
    // Ends a drag with nothing done; false when there is none.
    bool cancelDrag();

    // The document changed: page i is the one that was at was[i], UINT32_MAX for a new one; `redraw` look different,
    // `resized` have another shape.
    void moved(const std::vector<std::uint32_t>& was, const std::vector<std::size_t>& redraw, const std::vector<std::size_t>& resized);

    // Something is dragged over the scene point: the line where it would go; no value outside of the grid.
    std::optional<std::size_t> aim(float sceneX, float sceneY);
    void endAim();
    void fade(bool chosen); // the chosen pages, while they are dragged
    // The chosen pages under the pointer, with how many.
    [[nodiscard]] std::unique_ptr<Node> ghost(Renderer& renderer);

  private:
    struct Cell {
      Node* node = nullptr;
      Image* image = nullptr;
      Box* ring = nullptr;
      Node* mark = nullptr;  // the filled circle with its tick
      Box* offer = nullptr;  // the empty one under the pointer
      Label* number = nullptr;
    };
    [[nodiscard]] float shape() const; // height of a cell by its width
    void plan();
    void sync();      // nodes and pictures for the rows in view
    void syncSoon();  // after the event
    void dropCells();
    [[nodiscard]] Cell makeCell(Renderer& renderer, std::size_t page);
    [[nodiscard]] RectF sheet(std::size_t page) const; // in its cell
    void dress(std::size_t page);
    void dressAll();
    void press(const InputArea::PointerData& data);
    void motion(const InputArea::PointerData& data);
    void hover(std::optional<std::size_t> page);
    [[nodiscard]] bool onMark(std::size_t page, float x, float y) const;
    void setAll(bool on);
    void range(std::size_t from, std::size_t to);
    void told();

    Host m_host;
    PagePictures m_pictures;
    std::vector<bool> m_chosen; // by page
    std::size_t m_anchor = 0;   // of a range
    std::size_t m_current = 0;
    std::optional<std::size_t> m_reveal;
    bool m_faded = false;

    float m_cell = 144.0F;
    float m_width = 0.0F;
    float m_height = 0.0F;
    float m_least = 0.0F; // height of the canvas: a press under the pages is on it too
    float m_shape = 0.0F; // counted when needed
    GridPlan m_plan;
    ScrollView* m_scroll = nullptr;
    InputArea* m_canvas = nullptr;
    Box* m_line = nullptr;
    Box* m_band = nullptr;
    float m_offset = 0.0F;
    bool m_syncDue = false;
    std::unordered_map<std::size_t, Cell> m_cells;
    ScrollView::DragHover m_edge;

    struct Press {
      std::optional<std::size_t> page;
      float x = 0.0F; // on the canvas
      float y = 0.0F;
      float sceneX = 0.0F;
      float sceneY = 0.0F;
      bool only = false; // released in place it leaves this page chosen alone
      bool moves = false;
      std::vector<bool> before; // a band adds to it
    };
    std::optional<Press> m_press;
    std::optional<std::size_t> m_hovered;
    std::optional<std::size_t> m_lastPage; // of the last click, for a double one
    std::uint32_t m_lastTime = 0;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
