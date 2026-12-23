#pragma once

#include "ui/controls/flex.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

namespace settings {

  // How many of `heights` (cards in reading order, `gap` apart) go in the first of two columns: the most even split, or
  // `previous` while that is still close to even, so a card does not change column when a row appears or folds.
  [[nodiscard]] std::size_t splitIntoColumns(
      std::span<const float> heights, float gap, std::optional<std::size_t> previous = std::nullopt
  );

  // The splits a page shows, kept across rebuilds; another page, or a run with another number of cards (a page that is
  // still loading), starts anew.
  struct PageColumnsState {
    struct Split {
      std::size_t cards = 0;
      std::size_t first = 0;
    };
    std::string page;
    std::vector<Split> splits;
  };

  // A Settings page's cards: a plain vertical list, or two columns read left then right. Cards stay in reading order as
  // children, so keyboard focus follows the columns. A row or label between cards belongs to the card above it; what
  // comes before the first card (the title), and a card given to spanLast, takes the whole width.
  class PageColumns : public Flex {
  public:
    explicit PageColumns(PageColumnsState& state) : m_state(&state) {}

    // `columnGap` and `singleWidth` in surface px; `singleWidth` caps a page whose cards fill one column only.
    void setColumns(bool two, float columnGap, float singleWidth);
    void beginPage(std::string page);
    void spanLast();

    std::unique_ptr<Node> removeChild(Node* child) override;

  protected:
    void doLayout(Renderer& renderer) override;
    LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
    void doArrange(Renderer& renderer, const LayoutRect& rect) override;

  private:
    float place(Renderer& renderer, float width, bool arrangeChildren);

    PageColumnsState* m_state;
    std::unordered_set<const Node*> m_spanning;
    bool m_two = false;
    float m_columnGap = 0.0F;
    float m_singleWidth = 0.0F;
  };

  // Lets the card a page added last take the whole width of a two-column page.
  void spanPageColumns(Flex& content);

} // namespace settings
