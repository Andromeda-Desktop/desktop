#pragma once

#include "ui/controls/flex.h"
#include "ui/controls/focus_ring.h"

#include <functional>
#include <string>
#include <vector>

class InputArea;
class SelectionList;
class StatusRow;
struct KeyboardEvent;

// The library's sections: one keyboard stop, Up and Down move the selection. Narrower than half a sidebar it is the
// window's icon rail.
class LibrarySidebar final : public Flex {
public:
  struct Entry {
    int id = 0;
    std::string symbol;
    std::string name;
  };

  LibrarySidebar(float scale, float width, std::vector<Entry> entries, int selected, std::function<void(int id)> onSelect);

  void select(int id);
  bool onKey(const KeyboardEvent& event);
  [[nodiscard]] InputArea* focusArea() const noexcept { return m_focus; }

protected:
  void doLayout(Renderer& renderer) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;

private:
  void paintRows();
  void placeRing();
  [[nodiscard]] StatusRow* selectedRow() const;

  std::vector<Entry> m_entries;
  std::vector<StatusRow*> m_rows;
  int m_selected = 0;
  std::function<void(int)> m_onSelect;
  SelectionList* m_list = nullptr;
  InputArea* m_focus = nullptr;
  FocusRing m_ring;
};
