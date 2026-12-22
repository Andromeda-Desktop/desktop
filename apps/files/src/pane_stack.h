#pragma once

#include "render/scene/node.h"

#include <functional>
#include <memory>
#include <vector>

class Flex;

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
  PaneStack(std::unique_ptr<Flex> view, Flex* panes, Flex* foot, Bars bars);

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

  // The shown share (0..1) of each pane; runs again after each layout.
  void show(float detailsShare, float terminalShare);

protected:
  void doLayout(Renderer& renderer) override;
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;

private:
  Bars m_bars;
  Flex* m_view = nullptr;
  Flex* m_panes = nullptr;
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
};
