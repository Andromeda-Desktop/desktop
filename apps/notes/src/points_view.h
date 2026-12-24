#pragma once

#include "key_points.h"
#include "library.h"
#include "places.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Box;
class Button;
class Flex;
class Input;
class InputArea;
class InputDispatcher;
class Label;
class Node;
class Renderer;
class ScrollView;
class Segmented;

namespace notes {

  // Key Points and Today: a title, the filter, the cards and the line that adds a key point. Only the cards and lines in
  // sight have nodes.
  class PointsView {
  public:
    struct Actions {
      std::function<void(const Card&, const desk::notes::ListedLine&)> toggle;
      std::function<void(const Card&, const desk::notes::ListedLine&)> open;
      std::function<void(const std::string& words)> add;
      std::function<void(const Node* anchor)> chooseNote;
      // The filter or the empty state changed what there is to show.
      std::function<void(PointFilter)> filter;
      std::function<void()> showAll; // Today with nothing due offers Key Points
    };

    PointsView(InputDispatcher& input, Actions actions);
    ~PointsView();
    PointsView(const PointsView&) = delete;
    PointsView& operator=(const PointsView&) = delete;

    std::unique_ptr<Node> build(float scale);
    // The top line, where the window buttons and the sidebar button go.
    [[nodiscard]] Flex* head() const { return m_head; }
    void resize(float width, float height, std::size_t columns);

    struct Content {
      std::shared_ptr<const Catalogue> catalogue;
      Place place = Place::KeyPoints; // or Today
      PointFilter filter = PointFilter::Open;
      const std::vector<desk::notes::Row>* found = nullptr;
      std::string query;
      std::chrono::year_month_day today;
      when::Clock clock;
    };
    void show(const Content& content);
    // The note a new line goes to; empty: a new note is made.
    void setTarget(const std::string& title);
    void setWarning(const std::string& text);

    [[nodiscard]] bool handleKey(std::uint32_t sym);
    [[nodiscard]] bool adding() const { return m_adding; }
    void startAdding();
    void stopAdding();

  private:
    class Surface;
    class Canvas;
    struct Line;
    struct CardNode;

    void layout(Renderer& renderer);
    void buildCards(Renderer& renderer);
    void bind(Renderer& renderer, CardNode& node, std::size_t card, std::size_t first, std::size_t end, float width);
    void paintLine(Renderer& renderer, Line& line, const Card& card, std::size_t index, float width);
    [[nodiscard]] std::unique_ptr<CardNode> makeCard();
    void makeLine(CardNode& card);
    void showEmpty();
    void showAddRow();
    void leftArea();
    [[nodiscard]] bool pointerOnCards() const;
    void moveCursor(int step);
    [[nodiscard]] std::size_t lineCount() const;
    // The card and its line at a position of all lines, cards in order.
    [[nodiscard]] std::pair<std::size_t, std::size_t> lineAt(std::size_t position) const;
    void changed();

    InputDispatcher& m_input;
    Actions m_actions;
    float m_scale = 1.0F;
    float m_textScale = 1.0F; // the cards are placed for this Text Size
    float m_width = 0.0F;
    float m_height = 0.0F;
    std::size_t m_columns = 2;

    std::shared_ptr<const Catalogue> m_catalogue;
    Place m_place = Place::KeyPoints;
    PointFilter m_filter = PointFilter::Open;
    std::string m_query;
    std::chrono::year_month_day m_today;
    when::Clock m_clock;
    std::vector<Card> m_cards;
    std::vector<CardPlace> m_places;
    float m_total = 0.0F;
    std::uint64_t m_version = 0; // of what the card nodes show
    std::optional<std::size_t> m_cursor;
    bool m_reveal = false; // the cursor is to be scrolled into view
    bool m_adding = false;
    std::string m_target;
    int m_empty = -1; // which empty state is built

    Surface* m_root = nullptr;
    Box* m_plane = nullptr;
    Flex* m_head = nullptr;
    Label* m_title = nullptr;
    Segmented* m_segmented = nullptr;
    Label* m_warning = nullptr;
    ScrollView* m_scroll = nullptr;
    Canvas* m_canvas = nullptr;
    Flex* m_emptyHost = nullptr;
    InputArea* m_addArea = nullptr;
    Flex* m_addRow = nullptr;
    Flex* m_addField = nullptr;
    Input* m_addInput = nullptr;
    Button* m_addTarget = nullptr;
    std::vector<std::unique_ptr<CardNode>> m_pool;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace notes
