#pragma once

#include "app/app_popover.h"
#include "render/scene/node.h"

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace viewer {

  // What the popover of a copy holds: a head, rows that come and go with the choices, and a foot at the card's lower
  // edge. It stays while the card goes to another size: a row opens or closes as far as the card has come, and the foot
  // moves with the edge, so nothing in it jumps.
  class CopySheet final : public Node, public AppPopover::Follower {
  public:
    // Scaled px.
    struct Space {
      float side = 0.0F;
      float top = 0.0F;
      float bottom = 0.0F;
      float gap = 0.0F; // between two rows, and to the head and the foot
    };

    class Rows final : public Node {
    public:
      explicit Rows(Space space) : m_space(space) { setClipChildren(true); }
      // Ahead of `before`, a row that is there; else the last one.
      Node* add(std::unique_ptr<Node> row, bool shown = true, const Node* before = nullptr);
      // From the next change of size on.
      void show(const Node* row, bool shown);

    protected:
      void doLayout(Renderer& renderer) override;

    private:
      friend class CopySheet;
      struct Row {
        Node* clip = nullptr;
        Node* node = nullptr;
        float from = 1.0F; // of its height
        float to = 1.0F;
        float now = 1.0F;
      };
      Space m_space;
      std::vector<Row> m_rows;
    };

    CopySheet(std::unique_ptr<Node> head, std::unique_ptr<Node> foot, Space space);
    // In place of those there are, which fade out as these fade in.
    void setRows(std::unique_ptr<Rows> rows);
    [[nodiscard]] Rows* rows() const noexcept { return m_rows; }

    void cardLeaves() override;
    void cardAt(float way) override;

  protected:
    void doLayout(Renderer& renderer) override;

  private:
    void dropLeaving();

    Space m_space;
    Node* m_head = nullptr;
    Node* m_foot = nullptr;
    Rows* m_rows = nullptr;
    Rows* m_leaving = nullptr;
    std::uint32_t m_leavingAnim = 0;
  };

  // A node that came late fades in.
  void fadeIn(Node* node);

} // namespace viewer
