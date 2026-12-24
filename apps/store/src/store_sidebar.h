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

// The window's way around: Home and the new releases, then the places with how many apps stand in each. One keyboard
// stop, where Up and Down move the selection; narrower than half a sidebar it is the window's icon rail.
class StoreSidebar final : public Flex {
public:
  struct Entry {
    std::string id;
    std::string symbol;
    std::string name;
    std::string count;
    std::string group; // the title over this entry; empty: none
  };

  StoreSidebar(float scale, float width, std::vector<Entry> entries, std::string selected,
               std::function<void(const std::string& id)> onSelect);

  // "" selects none (an app's page that was opened from a search).
  void select(const std::string& id);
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
  std::string m_selected;
  std::function<void(const std::string&)> m_onSelect;
  SelectionList* m_list = nullptr;
  InputArea* m_focus = nullptr;
  FocusRing m_ring;
};
