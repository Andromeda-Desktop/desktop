#include "shell/settings/duration_choices.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_choices.h"

#include <array>

namespace settings {

  std::pair<std::string_view, long> durationUnit(std::int64_t seconds) {
    static constexpr std::array<std::pair<std::int64_t, std::string_view>, 5> kUnits{{
        {30 * 86400, "time.units.month"},
        {7 * 86400, "time.units.week"},
        {86400, "time.units.day"},
        {3600, "time.units.hour"},
        {60, "time.units.minute"},
    }};
    for (const auto& [size, key] : kUnits) {
      if (seconds >= size && seconds % size == 0) {
        return {key, static_cast<long>(seconds / size)};
      }
    }
    return {"time.units.second", static_cast<long>(seconds)};
  }

  std::string durationLabel(std::int64_t seconds) {
    const auto [key, count] = durationUnit(seconds);
    return i18n::trp(key, count);
  }

  SelectSetting durationSelect(
      std::span<const double> offered, std::int64_t stored, std::int64_t secondsPerUnit, const std::string& zeroLabel
  ) {
    SelectSetting select{.options = {}, .selectedValue = std::to_string(stored)};
    select.valueType = SelectValueType::Integer;
    for (const double choice : choiceValues(offered, static_cast<double>(stored))) {
      const auto value = static_cast<std::int64_t>(choice);
      select.options.push_back(
          SelectOption{
              .value = std::to_string(value),
              .label = value == 0 ? zeroLabel : durationLabel(value * secondsPerUnit),
          }
      );
    }
    return select;
  }

} // namespace settings
