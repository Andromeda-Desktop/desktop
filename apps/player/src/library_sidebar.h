#pragma once

#include "ui/controls/flex.h"
#include "ui/controls/focus_ring.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class InputArea;
class SelectionList;
class StatusRow;
struct KeyboardEvent;

// The library's sections and playlists: one keyboard stop, Up and Down move the selection.
class LibrarySidebar final : public Flex {
public:
  struct Entry {
    int id = 0;
    std::string symbol;
    std::string name;
    std::string detail; // at the end of the row
  };
  // The playlists, under a header with a button that makes one.
  struct Playlists {
    bool shown = true; // with music
    std::vector<Entry> entries;
    std::function<void()> create;
    std::function<void(int id, float sceneX, float sceneY)> menu; // a secondary click on one
  };

  // Narrower than half a sidebar it is the window's icon rail, which has no room for names: it leaves `playlists` out.
  [[nodiscard]] static bool isRail(float scale, float width);
  LibrarySidebar(float scale, float width, std::vector<Entry> entries, Playlists playlists, int selected,
                 std::function<void(int id)> onSelect);

  void select(int id);
  // The row's name becomes a field; `done` gets the new name, nullopt on Escape. Null without that row; else what to focus.
  InputArea* rename(int id, std::function<void(std::optional<std::string>)> done);
  bool onKey(const KeyboardEvent& event);
  [[nodiscard]] InputArea* focusArea() const noexcept { return m_focus; }

protected:
  void doLayout(Renderer& renderer) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;

private:
  std::unique_ptr<StatusRow> makeRow(const Entry& entry, bool rail);
  void paintRows();
  void placeRing();
  [[nodiscard]] StatusRow* selectedRow() const;

  float m_scale;
  std::vector<Entry> m_entries;
  std::vector<StatusRow*> m_rows;
  int m_selected = 0;
  std::function<void(int)> m_onSelect;
  SelectionList* m_list = nullptr;
  InputArea* m_focus = nullptr;
  FocusRing m_ring;
};
