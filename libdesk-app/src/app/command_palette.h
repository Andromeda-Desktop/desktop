#pragma once

#include "app/palette_model.h"
#include "render/scene/node.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class AnimationManager;
class Box;
class Flex;
class Input;
class InputArea;
class Label;

// The command palette (rulebook 8, "Pane commands"): a prompt line docked to the bottom of a pane and the results card
// above it, best match next to the line. The root is out of its parent's layout: the owner calls root->layout() after
// build(), after place() and after each relayout request, then afterLayout().
class CommandPalette {
public:
  struct NoMatch {
    std::string title;
    std::string hint;
  };
  struct Host {
    std::function<void(const desk::palette::Item&)> run;      // Enter or a click on a row that can run
    std::function<void(const std::string& query)> runNoMatch; // Enter while nothing matches; may be empty
    std::function<NoMatch(const std::string& query)> noMatch; // the card while nothing matches; empty: no card
    std::function<void(const desk::palette::Item*)> current;  // the current row changed; null: none; may be empty
    std::function<void()> close;                              // Escape, or focus left the field
    std::function<void()> relayout;                           // the rows changed
    std::string placeholder;
    // Runs on every change of the field, and once in build(): may call setItems, returns the text to rank by. Empty: all
    // of the field's text.
    std::function<std::string(const std::string& text)> query;
    std::string text;                    // what the field opens with
    std::string glyph = "chevron-right"; // the line's symbol
    // The items are one list: without recent picks or sessions all of them show under an empty text, the current row
    // keeps its own end text, and "theme" is no prefix.
    bool list = false;
  };
  using Rect = LayoutRect;

  // recent: ids of the last picks, newest first.
  CommandPalette(AnimationManager& animations, std::vector<desk::palette::Item> items, std::vector<std::string> recent,
                 Host host);

  // dim: the pane area under its caption; dock: the area whose bottom holds the palette (inset p8).
  [[nodiscard]] std::unique_ptr<Node> build(float scale, float slotWidth, float slotHeight, Rect dim, Rect dock);
  // Moves the built palette to another slot or pane; the text and the current row stay.
  void place(float slotWidth, float slotHeight, Rect dim, Rect dock);
  // Shows the palette at `dim` and `dock` over its layout while its pane moves.
  void slide(Rect dim, Rect dock);
  // Replaces the items; outside Host::query the list ranks again and the current row stays when it is still there.
  void setItems(std::vector<desk::palette::Item> items);
  // The footnote at the end of the line, from Host::query on; empty: none. The next relayout shows it.
  void setHelp(const std::string& text);
  [[nodiscard]] InputArea* focusArea() const;
  // Places the lens and the card shadows; with `animate` the lens travels after an Up or Down and the top edge of the
  // results glides to the new number of rows.
  void afterLayout(bool animate);
  void grow();
  // `done` runs once the root may leave the scene.
  void shrink(std::function<void()> done);
  // The host callbacks stop: nodes still in the scene call nothing.
  void detach();

private:
  [[nodiscard]] std::string ask(const std::string& text);
  void filter();
  void fillRows();
  void moveCurrent(int by);
  void setCurrent(std::size_t index);
  bool key(std::uint32_t sym, std::uint32_t mods);
  void pick(std::size_t index);
  void placeShadows();
  void settleHeight(bool animate);
  void showHeight(float rise);
  void showSlide();
  [[nodiscard]] std::unique_ptr<Flex> makeRow(std::size_t index, bool current);

  AnimationManager& m_animations;
  std::vector<desk::palette::Item> m_items;
  std::vector<std::string> m_recent;
  Host m_host;
  bool m_detached = false; // closed: host callbacks are no longer called
  bool m_asking = false;   // Host::query runs
  std::string m_query;     // the field's text
  std::string m_rank;      // the part of it the items rank by
  std::vector<desk::palette::Match> m_list; // nearest the line first
  bool m_sections = false;            // m_list holds recent picks, then sessions, under their headers
  std::size_t m_recentCount = 0;      // with sections: m_list starts with this many recent picks
  std::size_t m_current = 0;
  std::size_t m_offset = 0; // the first shown entry of m_list
  float m_scale = 1.0F;
  float m_rowWidth = 0.0F;
  Rect m_dock;               // where the layout docks
  float m_shift = 0.0F;      // slide: the way from there
  float m_stretch = 0.0F;    // slide: and how much wider
  float m_lensTarget = 0.0F; // the current row's y in the results card
  float m_lensY = 0.0F;
  bool m_lensShown = false;
  bool m_travel = false; // the current row moved (Up, Down): the lens travels instead of jumping
  std::uint32_t m_lensAnim = 0;
  float m_height = 0.0F; // the results card's laid-out height, 0 while it is hidden
  float m_rise = 0.0F;   // how far its top edge shows above that; the rows stay where they are
  std::uint32_t m_riseAnim = 0;
  std::uint32_t m_fade = 0; // the whole palette's opacity, in and out
  Node* m_root = nullptr;
  Box* m_shade = nullptr;
  Flex* m_stack = nullptr;
  Flex* m_results = nullptr;
  Flex* m_rows = nullptr; // the results card's lines, under the lens
  std::vector<Label*> m_ends; // the shown rows' subs at the end
  Flex* m_line = nullptr;
  Box* m_lens = nullptr;
  Box* m_lensEdge = nullptr;
  Box* m_resultsShadow = nullptr;
  Box* m_lineShadow = nullptr;
  Input* m_input = nullptr;
  Label* m_help = nullptr;
};
