#pragma once

#include "places.h"
#include "ui/controls/flex.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Box;
class Glyph;
class Input;
class Label;
class SelectionList;

namespace notes {

  struct SearchActions {
    std::function<void(const std::string&)> changed;
    std::function<bool(std::uint32_t sym, std::uint32_t modifiers)> key;
  };

  std::unique_ptr<Flex> searchRow(float scale, float padding, const std::string& query, SearchActions actions,
                                  Input** out);

  // Search, the places, the notebooks and Recently Deleted. With no search actions the field is elsewhere.
  class Sidebar final : public Flex {
  public:
    struct Actions {
      std::function<void(const Selection&)> select;
      std::function<void()> newNotebook;
      std::optional<SearchActions> search;
    };

    // strip: a narrow window's icons, each at the height it has in the whole sidebar.
    Sidebar(float scale, bool strip, const std::vector<std::string>& notebooks, const Counts& counts, const Selection& selection,
            const std::string& query, Actions actions);

    void update(const Counts& counts, const Selection& selection, bool animate);
    [[nodiscard]] Input* searchInput() const { return m_search; }

  private:
    struct Entry {
      Selection selection;
      SelectionList* list = nullptr;
      Flex* row = nullptr;
      Glyph* symbol = nullptr; // a notebook has a dot in its place
      Label* name = nullptr;
      Label* count = nullptr;
    };

    void addRow(SelectionList& list, const Selection& selection, const std::string& name, const char* symbol);
    void paint(const Counts& counts);

    float m_scale;
    bool m_strip;
    Actions m_actions;
    Selection m_selection;
    Input* m_search = nullptr;
    std::vector<SelectionList*> m_lists;
    std::vector<Entry> m_entries;
  };

} // namespace notes
