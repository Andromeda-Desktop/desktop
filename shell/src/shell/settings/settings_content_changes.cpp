#include "shell/settings/settings_content_changes.h"

#include "compositors/settings_writes.h"
#include "shell/settings/settings_group.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_content_gestures.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pages.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/number_text.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace settings {
  namespace {

    using andromeda::config::ChangeRecord;
    using andromeda::config::SettingChange;

    constexpr std::size_t kMaxValueLength = 28;

    // The keyboard and pointer rows are drawn by their page and have no registry entry.
    struct InputRow {
      std::string_view key;
      std::string_view page;
      std::string_view label;
    };
    constexpr auto kInputRows = std::to_array<InputRow>({
        {"input.cursor.hide_timeout_ms", "mouse", "settings.input.pointer.hide-after"},
        {"input.cursor.hide_when_typing", "mouse", "settings.input.pointer.hide-while-typing"},
        {"input.cursor.shake_to_find", "mouse", "settings.input.pointer.shake"},
        {"input.cursor.size", "mouse", "settings.input.pointer.size"},
        {"input.cursor.theme", "mouse", "settings.input.pointer.theme"},
        {"input.keyboard.layout", "keyboard", "settings.changes.languages"},
        {"input.keyboard.numlock_toggle", "keyboard", "settings.input.keyboard.numlock"},
        {"input.keyboard.options", "keyboard", "settings.changes.special-keys"},
        {"input.keyboard.repeat_delay", "keyboard", "settings.input.keyboard.repeat-delay"},
        {"input.keyboard.repeat_rate", "keyboard", "settings.input.keyboard.repeat-rate"},
        {"input.keyboard.track_layout", "keyboard", "settings.input.keyboard.track-layout"},
        {"input.keyboard.variant", "keyboard", "settings.input.keyboard.variant"},
        {"input.mac_edit_shortcuts", "keyboard", "settings.input.keyboard.mac-edit-shortcuts"},
        {"input.middle_click_paste", "mouse", "settings.input.pointer.middle-click-paste"},
        {"input.mouse.accel_profile", "mouse", "settings.input.accel-profile"},
        {"input.mouse.left_handed", "mouse", "settings.input.touchpad.left-handed"},
        {"input.mouse.natural_scroll", "mouse", "settings.input.touchpad.natural-scroll"},
        {"input.mouse.sensitivity", "mouse", "settings.input.speed"},
        {"input.tablet.enabled", "mouse", "settings.input.tablet.enabled"},
        {"input.tablet.left_handed", "mouse", "settings.input.touchpad.left-handed"},
        {"input.touch.enabled", "mouse", "settings.input.touchscreen"},
        {"input.touchpad.accel_profile", "mouse", "settings.input.accel-profile"},
        {"input.touchpad.click_method", "mouse", "settings.input.touchpad.click-method"},
        {"input.touchpad.disable_on_external_mouse", "mouse", "settings.input.touchpad.disable-on-external-mouse"},
        {"input.touchpad.disable_while_typing", "mouse", "settings.input.touchpad.disable-while-typing"},
        {"input.touchpad.drag_lock", "mouse", "settings.input.touchpad.drag-lock"},
        {"input.touchpad.enabled", "mouse", "settings.input.touchpad.enabled"},
        {"input.touchpad.left_handed", "mouse", "settings.input.touchpad.left-handed"},
        {"input.touchpad.natural_scroll", "mouse", "settings.input.touchpad.natural-scroll"},
        {"input.touchpad.natural_swipe", "mouse", "settings.input.touchpad.natural-swipe"},
        {"input.touchpad.scroll_factor", "mouse", "settings.input.touchpad.scroll-speed"},
        {"input.touchpad.sensitivity", "mouse", "settings.input.speed"},
        {"input.touchpad.tap", "mouse", "settings.input.touchpad.tap"},
        {"input.touchpad.tap_and_drag", "mouse", "settings.input.touchpad.tap-and-drag"},
        {"input.touchpad.tap_button_map", "mouse", "settings.input.touchpad.tap-map"},
    });

    // What those rows call the values they write.
    constexpr auto kInputValues = std::to_array<std::pair<std::string_view, std::string_view>>({
        {"flat", "settings.input.accel.flat"},
        {"adaptive", "settings.input.accel.adaptive"},
        {"button_areas", "settings.input.touchpad.click-method.button-areas"},
        {"clickfinger", "settings.input.touchpad.click-method.clickfinger"},
        {"left_right_middle", "settings.input.touchpad.tap-map.lrm"},
        {"left_middle_right", "settings.input.touchpad.tap-map.lmr"},
        {"timeout", "settings.input.touchpad.drag-lock.timeout"},
        {"sticky", "settings.input.touchpad.drag-lock.sticky"},
        {"global", "settings.input.keyboard.track-layout.global"},
        {"window", "settings.input.keyboard.track-layout.window"},
    });

    // A change's path as a registry row writes it.
    std::vector<std::string> rowPath(const std::vector<std::string>& path) {
      return path.size() == 2 && path[0] == ConfigService::kCompositorRoot ? compositorSettingPath(path[1]) : path;
    }

    // The registry holds the rows of one bar; another bar has the same ones.
    bool samePath(const std::vector<std::string>& row, const std::vector<std::string>& path) {
      if (row.size() != path.size()) {
        return false;
      }
      for (std::size_t i = 0; i < row.size(); ++i) {
        if (row[i] != path[i] && !(i == 1 && row[0] == "bar" && path[0] == "bar")) {
          return false;
        }
      }
      return true;
    }

    const SettingEntry* rowOf(std::span<const SettingEntry> registry, const std::vector<std::string>& path) {
      if (const auto own = std::ranges::find_if(
              registry, [&path](const SettingEntry& entry) { return !entry.path.empty() && samePath(entry.path, path); }
          );
          own != registry.end()) {
        return &*own;
      }
      const auto other = std::ranges::find_if(registry, [&path](const SettingEntry& entry) {
        const auto* toggle = std::get_if<ToggleSetting>(&entry.control);
        return (toggle != nullptr && !toggle->valuePath.empty() && samePath(toggle->valuePath, path))
            || std::ranges::any_of(entry.linkedPaths, [&path](const auto& linked) { return samePath(linked, path); });
      });
      return other != registry.end() ? &*other : nullptr;
    }

    std::string onOff(bool on) { return i18n::tr(on ? "common.states.on" : "common.states.off"); }

    std::optional<double> numberOf(const toml::node& value) {
      if (value.is_number()) {
        return value.value<double>();
      }
      // The compositor's values are text.
      const auto text = value.value_or(std::string{});
      double number = 0.0;
      const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), number);
      return ec == std::errc{} && end == text.data() + text.size() ? std::optional(number) : std::nullopt;
    }

    std::string level(double value, bool integer, const std::string& suffix) {
      return formatSliderValue(value, integer) + (suffix.empty() ? std::string{} : " " + suffix);
    }

    std::string valueText(const toml::node& value, const SettingEntry* entry) {
      const auto text = value.value_exact<std::string>();
      const auto flag = value.is_boolean() ? value.value<bool>()
          : text == "true"                 ? std::optional(true)
          : text == "false"                ? std::optional(false)
                                           : std::nullopt;
      if (entry != nullptr) {
        if (const auto* toggle = std::get_if<ToggleSetting>(&entry->control);
            toggle != nullptr && !toggle->valuePath.empty() && text) {
          return onOff(*text == toggle->onValue);
        }
        if (const auto* select = std::get_if<SelectSetting>(&entry->control)) {
          const std::string key = text ? *text
              : flag                   ? (*flag ? "true" : "false")
              : value.is_integer()     ? std::to_string(value.value_or(std::int64_t{0}))
                                       : std::string{};
          const auto option = std::ranges::find(select->options, key, &SelectOption::value);
          if (option != select->options.end()) {
            return option->label;
          }
        }
        if (const auto number = numberOf(value)) {
          if (const auto* slider = std::get_if<SliderSetting>(&entry->control)) {
            return level(*number, slider->integerValue, slider->valueSuffix);
          }
          if (const auto* stepper = std::get_if<StepperSetting>(&entry->control)) {
            return level(*number, true, stepper->valueSuffix);
          }
        }
      }
      if (flag) {
        return onOff(*flag);
      }
      if (text) {
        if (const auto* named = std::ranges::find(kInputValues, *text, &decltype(kInputValues)::value_type::first);
            entry == nullptr && named != kInputValues.end()) {
          return i18n::tr(named->second);
        }
        const std::string shortText = StringUtils::truncateUtf8CodePoints(*text, kMaxValueLength);
        return shortText.size() < text->size() ? shortText + "…" : shortText;
      }
      if (const auto number = numberOf(value)) {
        return formatSliderValue(*number, value.is_integer());
      }
      return {}; // a list or a table says nothing in one line
    }

    // The clock and date formats read as the time they write: "14:20", not "{:%H:%M}".
    std::optional<std::string> formattedNow(const std::optional<toml::table>& stored, const SettingEntry* entry) {
      static const LocaleSettings kLocale;
      static const std::vector<std::string> kTime{"shell", "time_format"};
      static const std::vector<std::string> kDate{"shell", "date_format"};
      if (entry == nullptr || (entry->path != kTime && entry->path != kDate)) {
        return std::nullopt;
      }
      const std::string& byDefault = entry->path == kTime ? kLocale.timeFormat : kLocale.dateFormat;
      const std::string format =
          stored ? andromeda::config::storedNode(*stored)->value_or(std::string(byDefault)) : byDefault;
      return formatLocalTime(format.c_str());
    }

    std::string changeSide(const std::string& stored, const SettingEntry* entry, const SettingEntry* byDefault) {
      const auto value = andromeda::config::parseStoredValue(stored);
      if (auto now = formattedNow(value, entry)) {
        return *std::move(now);
      }
      if (value) {
        return valueText(*andromeda::config::storedNode(*value), entry);
      }
      const std::string shown = byDefault != nullptr ? settingShownText(*byDefault) : std::string{};
      return shown.empty() ? i18n::tr("settings.changes.default") : shown;
    }

    // "clipboard history" for {"shell", "clipboard_history"}.
    std::string plainName(const std::vector<std::string>& path) {
      std::string name = path.back();
      if (const auto dot = name.rfind('.'); dot != std::string::npos) {
        name.erase(0, dot + 1);
      }
      std::ranges::replace(name, '_', ' ');
      if (!name.empty()) {
        name[0] = static_cast<char>(name[0] >= 'a' && name[0] <= 'z' ? name[0] - 'a' + 'A' : name[0]);
      }
      return name;
    }

    // "gestures.four_pinch.in", in the words of the gesture's card.
    std::optional<ChangeText> gestureChange(const SettingChange& change) {
      const std::string_view key = change.path[1];
      for (const gestures::Slot& slot : gestures::kSlots) {
        const std::string prefix = "gestures." + std::string(slot.id) + ".";
        if (!key.starts_with(prefix)) {
          continue;
        }
        const std::string_view name = key.substr(prefix.size());
        const auto side = [&](const std::string& stored) {
          const auto value = andromeda::config::parseStoredValue(stored);
          const auto text = value ? andromeda::config::storedNode(*value)->value_or(std::string{}) : std::string{};
          if (text.empty() || text == "auto") {
            return i18n::tr("settings.changes.default");
          }
          if (name == "use") {
            return gestureUseName(gestures::shown(slot, {.use = text, .actions = {}}, false));
          }
          return name == "repeat" ? onOff(text == "true") : gestureActionName(text);
        };
        return ChangeText{
            .title = gestureName(slot), .page = "mouse", .before = side(change.before), .after = side(change.after)
        };
      }
      return std::nullopt;
    }

    // Settings without a row of their own: a bar as a whole, its widgets, a widget's options.
    std::optional<ChangeText> withoutRow(const SettingChange& change) {
      const auto& path = change.path;
      const bool came = change.before.empty();
      const auto whole = [&](std::string title, std::string page) {
        return ChangeText{
            .title = std::move(title),
            .page = std::move(page),
            .after = i18n::tr(came ? "settings.changes.added" : "settings.changes.removed")
        };
      };
      if (path[0] == "bar" && path.size() == 2 && path[1] != "order") {
        return whole(i18n::tr("settings.changes.bar", "name", path[1]), "bar");
      }
      if (path[0] == "bar" && path.size() == 4 && path[2] == "monitor") {
        return whole(i18n::tr("settings.changes.bar-on-screen", "name", path[3]), "bar");
      }
      if (path[0] == "dock" && path.size() == 3 && path[1] == "monitor") {
        return whole(i18n::tr("settings.changes.dock-on-screen", "name", path[2]), "desktop-dock");
      }
      if (path[0] == "bar"
          && std::ranges::contains(std::array{"start", "center", "end", "capsule_group"}, path.back())) {
        return ChangeText{.title = i18n::tr("settings.changes.bar-widgets"), .page = "bar"};
      }
      if (path[0] == "widget") {
        return ChangeText{.title = i18n::tr("settings.changes.bar-widgets"), .page = "bar"};
      }
      if (path[0] == "idle") {
        return ChangeText{.title = i18n::tr("settings.changes.when-away"), .page = "power"};
      }
      if (path[0] == ConfigService::kCompositorRoot && path.size() == 2) {
        if (auto text = gestureChange(change)) {
          return text;
        }
        const auto* row = std::ranges::find(kInputRows, path[1], &InputRow::key);
        if (row != kInputRows.end()) {
          return ChangeText{.title = i18n::tr(row->label), .page = std::string(row->page)};
        }
      }
      return std::nullopt;
    }

    struct Day {
      std::string caption;
      std::vector<std::size_t> records; // newest first
    };

    std::tm localDay(std::time_t time) {
      std::tm day{};
      localtime_r(&time, &day);
      return day;
    }

    std::string dayCaption(std::time_t time, std::time_t now) {
      const std::tm day = localDay(time);
      const auto isDaysAgo = [&](int days) {
        std::tm then = localDay(now);
        then.tm_mday -= days;
        std::mktime(&then);
        return then.tm_year == day.tm_year && then.tm_yday == day.tm_yday;
      };
      if (isDaysAgo(0)) {
        return i18n::tr("settings.changes.today");
      }
      if (isDaysAgo(1)) {
        return i18n::tr("settings.changes.yesterday");
      }
      const bool thisWeek = now - time < 6 * 24 * 3600;
      std::array<char, 48> text{};
      std::strftime(text.data(), text.size(), thisWeek ? "%A" : "%B", &day);
      return thisWeek ? std::string(text.data()) : std::format("{} {}", day.tm_mday, text.data());
    }

    std::string clockText(std::time_t time) {
      const std::tm day = localDay(time);
      std::array<char, 16> text{};
      std::strftime(text.data(), text.size(), "%H:%M", &day);
      return text.data();
    }

  } // namespace

  std::string settingShownText(const SettingEntry& entry) {
    if (const auto* toggle = std::get_if<ToggleSetting>(&entry.control)) {
      return onOff(toggle->checked);
    }
    if (const auto* slider = std::get_if<SliderSetting>(&entry.control)) {
      return level(slider->value, slider->integerValue, slider->valueSuffix);
    }
    if (const auto* stepper = std::get_if<StepperSetting>(&entry.control)) {
      return level(stepper->value, true, stepper->valueSuffix);
    }
    if (const auto* select = std::get_if<SelectSetting>(&entry.control)) {
      const auto option = std::ranges::find(select->options, select->selectedValue, &SelectOption::value);
      return option != select->options.end() ? option->label : std::string{};
    }
    return {};
  }

  ChangeText describeChange(
      const ChangeRecord& record, std::span<const SettingEntry> registry, std::span<const SettingEntry> defaults
  ) {
    const SettingEntry* row = nullptr;
    const SettingChange* titled = nullptr;
    std::unordered_set<const SettingEntry*> rows;
    for (const auto& change : record.changes) {
      const SettingEntry* found = rowOf(registry, rowPath(change.path));
      if (found == nullptr) {
        continue;
      }
      rows.insert(found);
      // The row whose own value moved names the change; of several, the first on its page.
      if (row == nullptr || found < row) {
        row = found;
        titled = &change;
      }
    }
    if (row != nullptr) {
      const auto path = rowPath(titled->path);
      const bool compositor =
          path[0] == ConfigService::kCompositorRoot || path[0] == ConfigService::kThemeOverridesRoot;
      // Both registries read the compositor and the theme as they are now, so those defaults have no value to show.
      const SettingEntry* byDefault = compositor ? nullptr : rowOf(defaults, path);
      return {
          .title = row->title,
          .page = std::string(settingsPageForEntry(*row).id),
          .before = changeSide(titled->before, row, byDefault),
          .after = changeSide(titled->after, row, byDefault),
          .others = rows.size() - 1,
      };
    }
    const SettingChange& change = record.changes.front();
    ChangeText text = withoutRow(change).value_or(ChangeText{.title = plainName(change.path)});
    if (text.after.empty()) {
      text.before = changeSide(change.before, nullptr, nullptr);
      text.after = changeSide(change.after, nullptr, nullptr);
    }
    return text;
  }

  void addSettingsChanges(Flex& content, const SettingsChangesContext& ctx) {
    if (ctx.undone != nullptr && ctx.putBack) {
      auto card = group::card(ctx.scale);
      card->addChild(group::row(
          i18n::tr("settings.changes.just-undone", "setting", describeChange(*ctx.undone, ctx.registry, ctx.defaults).title),
          group::button(i18n::tr("settings.changes.put-back"), ButtonVariant::Default, ctx.scale, ctx.putBack),
          ctx.scale
      ));
      content.addChild(std::move(card));
    }
    // A value written as the one it already had by default moved nothing the person sees.
    std::vector<ChangeText> texts(ctx.records.size());
    std::vector<Day> days;
    std::size_t listed = 0;
    for (std::size_t i = ctx.records.size(); i-- > 0;) {
      texts[i] = describeChange(ctx.records[i], ctx.registry, ctx.defaults);
      if (!texts[i].before.empty() && texts[i].before == texts[i].after && texts[i].others == 0) {
        continue;
      }
      ++listed;
      std::string caption = dayCaption(static_cast<std::time_t>(ctx.records[i].time), ctx.now);
      if (days.empty() || days.back().caption != caption) {
        days.push_back({.caption = std::move(caption)});
      }
      days.back().records.push_back(i);
    }
    if (days.empty()) {
      page_rows::addEmptyState(
          content, "history", i18n::tr("settings.changes.empty"), ctx.scale, i18n::tr("settings.changes.empty-hint")
      );
      return;
    }

    for (const Day& day : days) {
      std::unique_ptr<Node> undoDay;
      if (day.records.size() > 1) {
        undoDay = group::button(
            i18n::tr("settings.changes.undo-day"), ButtonVariant::Ghost, ctx.scale,
            [undo = ctx.undo, records = day.records] { undo(records); }
        );
      }
      Flex& card = group::add(content, day.caption, ctx.scale, std::move(undoDay));
      for (const std::size_t index : day.records) {
        const ChangeRecord& record = ctx.records[index];
        const ChangeText& text = texts[index];
        const SettingsPage* page = settingsPageFromId(text.page);
        std::string place = page != nullptr ? i18n::tr(settingsPageLabelKey(*page)) : std::string{};
        if (text.others > 0) {
          const std::string more = i18n::trp("settings.changes.others", static_cast<long>(text.others));
          place = place.empty() ? more : i18n::tr("settings.changes.place-and-others", "page", place, "others", more);
        }
        const std::string when = clockText(static_cast<std::time_t>(record.time));
        place = place.empty() ? when : place + " · " + when;
        Flex* row = page_rows::addTwoLineRow(card, {}, text.title, std::move(place), ctx.scale);
        row->setRadius(Style::scaledRadiusMd(ctx.scale));
        if (!text.before.empty()) {
          row->addChild(page_rows::valueText(text.before, ctx.scale));
          row->addChild(page_rows::symbol(
              Style::rtl() ? "chevron-left" : "chevron-right", Tokens::sizeSymbolInline * ctx.scale, ColorRole::Label3
          ));
        }
        if (!text.after.empty()) {
          row->addChild(
              ui::label({
                  .text = text.after,
                  .fontSize = Style::fontSizeBody * ctx.scale,
                  .color = colorSpecFromRole(ColorRole::Label1),
                  .maxLines = 1,
              })
          );
        }
        Node* undo = row->addChild(group::button(
            i18n::tr("settings.changes.undo"), ButtonVariant::Default, ctx.scale,
            [undo = ctx.undo, index] { undo({index}); }
        ));
        // A press anywhere else goes to the setting's page, never to Undo.
        undo->setZIndex(2);
        row->setCover(ui::inputArea({.onClick = [open = ctx.openPage, id = text.page](const InputArea::PointerData&) {
          if (open && !id.empty()) {
            open(id);
          }
        }}));
      }
      group::rule(card, ctx.scale);
    }

    if (ctx.undoAll) {
      auto end = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .fillWidth = true});
      end->addChild(group::button(
          i18n::tr("settings.changes.undo-all"), ButtonVariant::Default, ctx.scale,
          [ask = ctx.undoAll, count = listed] { ask(count); }
      ));
      content.addChild(std::move(end));
    }
  }

} // namespace settings
