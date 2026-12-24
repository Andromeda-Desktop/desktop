#pragma once

#include "render/scene/node.h"
#include "ui/controls/flex.h"

#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class Box;
class InputArea;

// The file panes of a window side by side: 0 leads and 1 trails, with a rule between them; pane 0 is alone without a
// split. The layout is the one a pane's motion ends at; show() draws the panes where the motion is, without a layout.
class FilePanes final : public Flex {
public:
  // How a pane shows: its width, and the share (0..1) of what only a pane of a split view has.
  struct Shown {
    float width = 0.0F;
    float split = 0.0F;
  };

  FilePanes();

  void setPane(std::size_t slot, std::unique_ptr<Node> pane);
  void setRule(std::unique_ptr<Box> rule, float width);
  // The leading pane's share of a split view; each pane keeps at least `least` px while the view has room for both.
  void setShare(float share, float least);
  [[nodiscard]] float share() const noexcept { return m_share; }
  // A drag on the rule: `moved` gets the new share while it moves, `settled` runs at its end and after a double click,
  // which makes the panes equal.
  void setGrip(float width, std::function<void(float share)> moved, std::function<void()> settled);
  [[nodiscard]] Node* pane(std::size_t slot) const noexcept { return m_panes[slot].content; }
  // Whether both panes have room in the layout, or `leaving` gives its room to the other one and takes no input.
  void dock(std::optional<std::size_t> leaving);
  // Takes a pane that left, and the rule; the pane that stays is pane 0 from now on.
  [[nodiscard]] std::vector<std::unique_ptr<Node>> take(std::size_t slot);

  // Draws the panes in a view of this size. away: 0 = both are in place, 1 = the trailing one is out at its edge, -1 =
  // the leading one is. With reduced motion the pane fades at its place.
  void show(float viewWidth, float height, float away);
  [[nodiscard]] Shown shown(std::size_t slot) const noexcept { return m_panes[slot].shown; }

protected:
  void doLayout(Renderer& renderer) override;
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override { arrangeByLayout(renderer, rect); }

private:
  struct Pane {
    Node* clip = nullptr; // the part of the pane on screen
    Node* content = nullptr;
    Shown shown;
  };
  [[nodiscard]] float leadWidth(float viewWidth) const noexcept; // of the leading pane in a split view this wide

  std::array<Pane, 2> m_panes;
  std::optional<std::size_t> m_leaving;
  Box* m_rule = nullptr;
  float m_ruleWidth = 0.0F;
  InputArea* m_grip = nullptr;
  float m_share = 0.5F;
  float m_least = 0.0F;
};

// The content of a Files window: the file view, the details pane at its trailing edge and the terminal pane under it.
// The layout is the one a pane's motion ends at; show() draws the panes where the motion is, without a layout.
class PaneStack final : public Node {
public:
  // A path bar in the view: its row, the rule beside it and the first child that stays at the trailing edge.
  struct Bar {
    Flex* row = nullptr;
    Node* rule = nullptr;
    const Node* trail = nullptr;
  };
  using Bars = std::function<std::vector<Bar>()>;

  // `panes` and `foot` are parts of `view` (a column): the file panes, and what stays under them. `bars`: the path bars
  // that show now.
  PaneStack(std::unique_ptr<Flex> view, FilePanes* panes, Flex* foot, Bars bars);

  [[nodiscard]] FilePanes& files() const noexcept { return *m_panes; }

  // over: the pane covers the view's edge and takes no room from it.
  void setDetails(std::unique_ptr<Flex> pane, float width, bool over);
  void setTerminal(std::unique_ptr<Node> pane, float height);
  void setTerminalHeight(float height);
  [[nodiscard]] Node* details() const noexcept;
  [[nodiscard]] Node* terminal() const noexcept { return m_terminal; }
  [[nodiscard]] std::unique_ptr<Node> takeDetails();
  [[nodiscard]] std::unique_ptr<Node> takeTerminal();

  // Whether the layout makes room for the pane: from the start of its opening to the start of its closing.
  void dockDetails(bool docked);
  void dockTerminal(bool docked);
  [[nodiscard]] bool detailsDocked() const noexcept { return m_detailsDocked; }

  // The shown share (0..1) of each pane at an edge, and `filesAway` of FilePanes::show; runs again after each layout.
  // With reduced motion a pane fades at its place.
  void show(float detailsShare, float terminalShare, float filesAway);
  // The width the next show() fills, while the window's sidebar slides; a layout sets it back to its own.
  void setShownWidth(float width) noexcept { m_shownWidth = width; }

protected:
  void doLayout(Renderer& renderer) override;
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;

private:
  Bars m_bars;
  Flex* m_view = nullptr;
  FilePanes* m_panes = nullptr;
  Flex* m_foot = nullptr;
  Flex* m_details = nullptr;
  Node* m_terminal = nullptr;
  float m_detailsWidth = 0.0F;
  float m_terminalHeight = 0.0F;
  bool m_detailsOver = false;
  bool m_detailsDocked = false;
  bool m_terminalDocked = false;
  // The sizes of the last layout: show() changes the frames.
  float m_viewWidth = 0.0F;
  float m_viewHeight = 0.0F;
  float m_panesHeight = 0.0F;
  float m_shownWidth = 0.0F;
};
