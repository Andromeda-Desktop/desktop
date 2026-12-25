#pragma once

#include "ui/controls/flex.h"
#include "ui/controls/focus_ring.h"

#include <chrono>
#include <functional>
#include <string>
#include <vector>

class InputArea;
class SelectionList;
class StatusRow;
struct KeyboardEvent;

// The pages, then the calendars with their signs, and a month at the foot. The
// pages are one keyboard stop, where Up and Down move the selection. Narrower
// than half a sidebar it is the window's icon rail, with the pages alone.
class TimeSidebar final : public Flex {
public:
  struct Entry {
    std::string id;
    std::string symbol;
    std::string name;
    std::string count;
  };
  struct Calendar {
    std::string name;
    std::string symbol;
    std::string note;
    bool hidden = false;
  };
  struct Props {
    std::vector<Entry> pages;
    std::string selected;
    std::vector<Calendar> calendars;
    std::chrono::year_month month; // on show
    std::chrono::local_days today;
    std::chrono::local_days day; // that the pages show
    int firstWeekday = 0;        // 0: Sunday
    std::function<void(const std::string& id)> onPage;
    std::function<void(const std::string& calendar)> onCalendar;
    std::function<void(const std::string& calendar, float sceneX, float sceneY)> onCalendarMenu;
    std::function<void(std::chrono::local_days day)> onDay;
    std::function<void(std::chrono::year_month month)> onMonth;
  };

  TimeSidebar(float scale, float width, float height, Props props);

  bool onKey(const KeyboardEvent& event);
  // The count at the end of a page's row, in place.
  void setCount(const std::string& page, const std::string& count);
  [[nodiscard]] InputArea* focusArea() const noexcept { return m_focus; }

protected:
  void doLayout(Renderer& renderer) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;

private:
  void addCalendars(float scale);
  void addMonth(float scale, float width);
  void placeRing();
  [[nodiscard]] StatusRow* selectedRow() const;

  Props m_props;
  std::vector<StatusRow*> m_rows;
  SelectionList* m_list = nullptr;
  InputArea* m_focus = nullptr;
  FocusRing m_ring;
};
