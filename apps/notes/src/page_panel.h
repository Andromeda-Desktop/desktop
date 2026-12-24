#pragma once

#include "app/app_popover.h"
#include "page_time.h"
#include "render/scene/node.h"

#include <array>
#include <functional>
#include <memory>
#include <string>

class Box;
class Button;
class Input;
class Label;
class Segmented;

namespace notes {

  // What the time panel shows, kept over its rebuilds.
  struct TimeModel {
    std::optional<desk::notes::When> when; // the line's mark
    when::Date today;
    std::chrono::year_month month; // the one the calendar shows
    when::Clock clock;
    unsigned firstWeekday = 1;    // 0 is Sunday
    bool reminds = false;         // the desktop reminds, and the line is not ticked
    std::optional<std::string> typed; // in the time field, not taken yet
    // The control that had the keys when a resize rebuilt the panel.
    enum class Keys : std::uint8_t { Panel, Quick, Previous, Next, Remove } keys = Keys::Panel;
  };

  // The popover of a line's time (SPEC-notes "Time panel"). Every choice is written at once.
  class TimePanel final : public Node, public AppPopover::KeyHandler {
  public:
    struct Actions {
      std::function<bool(const std::optional<desk::notes::When>&)> write; // nullopt removes; false when the line did not take it
      std::function<void()> close;
      std::function<void()> resize; // the panel's height changed; rebuilds it
    };

    // Its size in logical px. The width holds the longest quick day at the Text Size.
    [[nodiscard]] static float widthFor(Renderer& renderer, float scale);
    [[nodiscard]] static float heightFor(const TimeModel& model);

    TimePanel(std::shared_ptr<TimeModel> model, Actions actions, float scale);

    bool handlePopoverKey(const KeyboardEvent& event) override;

  private:
    void doLayout(Renderer& renderer) override;
    // Puts the model on the controls; `resized` when the calendar's height may have changed.
    void refresh();
    void choose(const when::Date& date);
    void write(const std::optional<desk::notes::When>& when);
    void browse(int months);
    void take(); // what stands in the time field
    // After a change of the month or the mark: the panel's height follows the weeks and the last row.
    void fit();

    std::shared_ptr<TimeModel> m_model;
    Actions m_actions;
    float m_scale = 1.0F;
    float m_height = 0.0F; // heightFor at the size the popover has
    TimeModel::Keys m_keys = TimeModel::Keys::Panel; // to give back once on the scene
    bool m_refreshing = false;
    std::vector<when::Date> m_days;

    Segmented* m_quick = nullptr;
    Label* m_monthName = nullptr;
    Button* m_previous = nullptr;
    Button* m_next = nullptr;
    std::array<Label*, 7> m_weekdays{};
    std::array<Button*, 42> m_cells{};
    Box* m_todayDot = nullptr;
    Box* m_rule = nullptr;
    Label* m_timeLabel = nullptr;
    Input* m_field = nullptr;
    Label* m_remindsAt = nullptr; // shown while a reminder will come
    Button* m_remove = nullptr;   // shown while the line has a mark
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace notes
