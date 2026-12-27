#include "shell/settings/quick_setting.h"

#include "compositors/settings_control.h"
#include "config/config_service.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_pages.h"

#include <algorithm>
#include <cmath>

namespace settings {

  namespace {

    double snapped(double value, double minValue, double maxValue, double step) {
      const double clamped = std::clamp(value, minValue, maxValue);
      return step > 0.0 ? std::clamp(minValue + std::round((clamped - minValue) / step) * step, minValue, maxValue)
                        : clamped;
    }

    std::string levelText(double value, bool integer, const std::string& suffix) {
      return formatSliderValue(value, integer) + (suffix.empty() ? std::string{} : " " + suffix);
    }

    ConfigOverrideValue levelValue(double value, bool integer) {
      return integer ? ConfigOverrideValue{static_cast<std::int64_t>(std::llround(value))} : ConfigOverrideValue{value};
    }

    std::string pathKey(const std::vector<std::string>& path) {
      std::string key;
      for (const auto& part : path) {
        key += key.empty() ? part : "." + part;
      }
      return key;
    }

  } // namespace

  std::optional<QuickSetting> quickSetting(const SettingEntry& entry) {
    const std::string_view page = settingsPageForEntry(entry).id;
    if (entry.section == SettingsSection::Security || page == "privacy" || page == "lock-screen") {
      return std::nullopt;
    }
    if (const auto* toggle = std::get_if<ToggleSetting>(&entry.control)) {
      const bool writes = !entry.path.empty() || !toggle->valuePath.empty() || toggle->groupedCommit;
      if (!toggle->enabled || toggle->onChange || !writes) {
        return std::nullopt;
      }
      return QuickSetting{.kind = QuickSetting::Kind::Switch, .on = toggle->checked};
    }
    if (entry.path.empty()) {
      return std::nullopt;
    }
    if (const auto* slider = std::get_if<SliderSetting>(&entry.control)) {
      // A signed radius carries its sign in a second control.
      if (slider->invertSlot == SliderSetting::InvertSlot::Toggle || slider->maxValue <= slider->minValue) {
        return std::nullopt;
      }
      return QuickSetting{
          .kind = QuickSetting::Kind::Level, .value = slider->value, .minValue = slider->minValue,
          .maxValue = slider->maxValue, .step = slider->step,
          .text = levelText(slider->value, slider->integerValue, slider->valueSuffix)
      };
    }
    if (const auto* stepper = std::get_if<StepperSetting>(&entry.control)) {
      const auto [low, high] = std::minmax(stepper->minValue, stepper->maxValue);
      if (low == high) {
        return std::nullopt;
      }
      return QuickSetting{
          .kind = QuickSetting::Kind::Level, .value = static_cast<double>(stepper->value),
          .minValue = static_cast<double>(low), .maxValue = static_cast<double>(high),
          .step = static_cast<double>(stepper->step),
          .text = levelText(stepper->value, true, stepper->valueSuffix)
      };
    }
    if (const auto* select = std::get_if<SelectSetting>(&entry.control)) {
      // The accent choices include a colour picker.
      if (select->options.size() < 2 || pathKey(entry.path) == "theme.accent_source") {
        return std::nullopt;
      }
      const auto it = std::ranges::find(select->options, select->selectedValue, &SelectOption::value);
      return QuickSetting{
          .kind = QuickSetting::Kind::Choice, .text = it != select->options.end() ? it->label : select->selectedValue
      };
    }
    return std::nullopt;
  }

  SettingWrite quickSettingWrite(const SettingEntry& entry, double value) {
    SettingWrite write;
    if (const auto* toggle = std::get_if<ToggleSetting>(&entry.control)) {
      const bool on = value != 0.0;
      if (toggle->groupedCommit) {
        write.values = toggle->groupedCommit(on);
      } else if (toggle->valuePath.empty()) {
        write.values.emplace_back(entry.path, on);
      } else {
        write.values.emplace_back(toggle->valuePath, on ? toggle->onValue : toggle->offValue);
      }
    } else if (const auto* slider = std::get_if<SliderSetting>(&entry.control)) {
      const double next = snapped(value, slider->minValue, slider->maxValue, slider->step);
      write.values.emplace_back(entry.path, levelValue(next, slider->integerValue));
      if (slider->linkedCommit) {
        std::ranges::move(slider->linkedCommit(next), std::back_inserter(write.values));
      }
    } else if (const auto* stepper = std::get_if<StepperSetting>(&entry.control)) {
      const auto [low, high] = std::minmax(stepper->minValue, stepper->maxValue);
      write.values.emplace_back(entry.path, levelValue(snapped(value, low, high, stepper->step), true));
    }
    return write;
  }

  SettingWrite quickSettingWrite(const SettingEntry& entry, std::string_view choice) {
    SettingWrite write;
    const auto* select = std::get_if<SelectSetting>(&entry.control);
    if (select == nullptr || !std::ranges::contains(select->options, choice, &SelectOption::value)) {
      return write;
    }
    const std::string value(choice);
    if (select->groupedCommit) {
      write.values = select->groupedCommit(value, entry.path);
      if (select->tiles && select->groupedClears) {
        write.clears = select->groupedClears(value);
        write.stashes = select->groupedStash ? select->groupedStash(value) : std::vector<OverrideStash>{};
      }
    } else if (value.empty() && !select->tiles
               && (select->valueType == SelectValueType::Integer || (select->clearOnEmpty && !select->segmented))) {
      write.clears.push_back(entry.path);
    } else if (select->valueType == SelectValueType::Integer && !select->tiles) {
      write.values.emplace_back(entry.path, static_cast<std::int64_t>(std::stoll(value)));
    } else if (select->valueType == SelectValueType::Boolean && !select->tiles) {
      write.values.emplace_back(entry.path, value == "true");
    } else {
      write.values.emplace_back(entry.path, value);
    }
    return write;
  }

  SettingWrite quickSettingReset(const SettingEntry& entry) {
    SettingWrite write;
    if (!entry.resetWrites.empty()) {
      write.values = entry.resetWrites;
      return write;
    }
    if (const auto* toggle = std::get_if<ToggleSetting>(&entry.control); toggle != nullptr && !toggle->valuePath.empty()) {
      write.clears.push_back(toggle->valuePath);
    } else if (!entry.path.empty()) {
      write.clears.push_back(entry.path);
    }
    std::ranges::copy(entry.linkedPaths, std::back_inserter(write.clears));
    return write;
  }

  void showQuickSetting(SettingEntry& entry, double value) {
    if (auto* toggle = std::get_if<ToggleSetting>(&entry.control)) {
      toggle->checked = value != 0.0;
    } else if (auto* slider = std::get_if<SliderSetting>(&entry.control)) {
      slider->value = snapped(value, slider->minValue, slider->maxValue, slider->step);
    } else if (auto* stepper = std::get_if<StepperSetting>(&entry.control)) {
      const auto [low, high] = std::minmax(stepper->minValue, stepper->maxValue);
      stepper->value = static_cast<int>(std::lround(snapped(value, low, high, stepper->step)));
    }
  }

  void showQuickSetting(SettingEntry& entry, std::string_view choice) {
    if (auto* select = std::get_if<SelectSetting>(&entry.control)) {
      select->selectedValue = choice;
    }
  }

  std::vector<std::pair<std::string, std::string>>
  takeCompositorWrites(SettingWrite& write, const ConfigService& config) {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& path : write.clears) {
      if (const auto key = compositorSettingKey(path)) {
        out.emplace_back(*key, std::string{});
      }
    }
    std::erase_if(write.clears, [](const auto& path) { return compositorSettingKey(path).has_value(); });
    std::erase_if(write.values, [&out](const auto& entry) {
      const auto key = compositorSettingKey(entry.first);
      if (key.has_value()) {
        out.emplace_back(*key, compositorSettingText(entry.second));
      }
      return key.has_value();
    });
    for (const OverrideStash& stash : write.stashes) {
      if (stash.op != OverrideStash::Op::Restore) {
        continue;
      }
      for (const auto& [path, value] : config.stashedOutside(stash)) {
        if (const auto key = compositorSettingKey(path)) {
          out.emplace_back(*key, value);
        }
      }
    }
    return out;
  }

  void commitCompositorWrites(
      SettingsControl& compositor, ConfigService& config,
      const std::vector<std::pair<std::string, std::string>>& writes
  ) {
    using namespace andromeda::config;
    std::vector<SettingChange> changes;
    for (const auto& [key, value] : writes) {
      std::vector<std::string> path{std::string(ConfigService::kCompositorRoot), key};
      const auto held = std::ranges::find(changes, path, &SettingChange::path);
      if (held != changes.end()) {
        held->after = value.empty() ? std::string{} : storedText(value);
        continue;
      }
      changes.push_back({
          .path = std::move(path),
          .before = compositor.customized(key) ? storedText(compositor.value(key)) : std::string{},
          .after = value.empty() ? std::string{} : storedText(value),
      });
    }
    config.noteChanges(std::move(changes));
    compositor.commitBatch([&] {
      for (const auto& [key, value] : writes) {
        compositor.set(key, value);
      }
    });
  }

} // namespace settings
