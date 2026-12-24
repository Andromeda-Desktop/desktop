#pragma once

#include "alarm_data.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

class Flex;
class Input;

// The form of an alarm, a new one or a change.
namespace alarm_form {

  struct Draft {
    std::optional<std::uint32_t> id; // nullopt: a new one
    AlarmForm before;
    AlarmForm form;
    std::string time; // what stands in the field, also while it is no time
  };

  struct Actions {
    std::function<void(Input& time)> built; // the time's field, each time the form is built
    std::function<void()> redraw;           // builds the form again from the draft
    std::function<void()> cancel;
    std::function<void()> save;
    std::function<void()> remove;
    std::function<void(const std::string& sound)> play;
  };

  [[nodiscard]] std::shared_ptr<Draft> draftOf(const TimeAlarm* alarm);
  // Takes the time out of its field; false while it is none.
  [[nodiscard]] bool settle(Draft& draft);
  [[nodiscard]] std::unique_ptr<Flex>
  sheet(const std::shared_ptr<Draft>& draft, const Actions& actions, int firstWeekday, float scale);

} // namespace alarm_form
