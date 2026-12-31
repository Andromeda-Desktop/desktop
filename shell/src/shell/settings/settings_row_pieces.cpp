#include "shell/settings/settings_row_pieces.h"

#include "config/config_service.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_selection_style.h"
#include "tokens/settings.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>
#include <variant>

namespace settings {
  namespace {

    // These glass amounts hold at 0.5, the design value.
    double held(std::string_view key, double value) {
      constexpr std::array<std::string_view, 4> kHeld{
          "andromeda.appearance.glass_blur", "andromeda.appearance.glass_lens",
          "andromeda.appearance.edge_reflection_strength", "andromeda.appearance.window_glass_tint"
      };
      return std::ranges::contains(kHeld, key) && std::abs(value - 0.5) < 0.08 ? 0.5 : value;
    }

  } // namespace

  std::unique_ptr<Node> Miniature::draw(float width, std::function<std::string()> body) const {
    Picture picture(width, pieces::kChoiceWidth, pieces::kChoiceHeight, Tokens::radiusR8);
    picture.wallpaper(renderer, wallpaper, {0.0F, 0.0F, pieces::kChoiceWidth, pieces::kChoiceHeight}, Tokens::radiusR8);
    picture.art(std::move(body));
    picture.root().setHitTestVisible(false);
    return picture.take();
  }

  RowPieces::RowPieces(SettingsControlFactory& factory, std::vector<const SettingEntry*> rows)
      : m_factory(factory), m_rows(std::move(rows)), m_scale(factory.scale()) {}

  const SettingEntry* RowPieces::row(std::initializer_list<std::string_view> keys) const {
    for (const std::string_view key : keys) {
      const auto it = std::ranges::find_if(m_rows, [key](const auto* row) { return settingRowKey(*row) == key; });
      if (it != m_rows.end()) {
        return *it;
      }
    }
    return nullptr;
  }

  void RowPieces::add(Flex& group, std::unique_ptr<Flex> piece, const std::vector<const SettingEntry*>& rows) const {
    const auto& calls = m_factory.context();
    addFollowButton(*piece, rows);
    Flex* shown = static_cast<Flex*>(group.addChild(std::move(piece)));
    for (const SettingEntry* row : rows) {
      if (row != nullptr
          && !m_sectionShown
          && !calls.scrollSection.empty()
          && calls.setScrollTarget
          && calls.scrollSection == settingsSectionId(row->section)) {
        m_sectionShown = true;
        calls.setScrollTarget(shown);
      }
      if (row == nullptr || calls.highlightKey.empty() || calls.highlightKey != settingEntryKey(*row)) {
        continue;
      }
      if (calls.setScrollTarget) {
        calls.setScrollTarget(shown);
      }
      const ColorSpec rest = shown->fill();
      shown->setFill(selectionStyle().highlightFill);
      if (calls.fadeHighlight) {
        calls.fadeHighlight(*shown, rest);
      }
    }
  }

  void RowPieces::addFollowButton(Flex& piece, const std::vector<const SettingEntry*>& rows) const {
    // A value written by hand in the config file stays: only the file can take it back.
    const auto& calls = m_factory.context();
    std::vector<std::vector<std::string>> own;
    for (const SettingEntry* row : rows) {
      if (row != nullptr
          && isMonitorOverrideSettingPath(row->path)
          && calls.configService != nullptr
          && calls.configService->hasOverride(row->path)) {
        own.push_back(row->path);
      }
    }
    if (own.empty() || piece.children().empty()) {
      return;
    }
    auto button = m_factory.makeGroupedResetButton(std::move(own), {}, i18n::tr("settings.actions.same-as-bar"));
    if (piece.direction() == FlexDirection::Horizontal) {
      piece.insertChildAt(piece.children().size() - 1, std::move(button));
      return;
    }
    // The card's own background comes first.
    const auto title = std::ranges::find_if(piece.children(), [](const auto& child) {
      return dynamic_cast<const Label*>(child.get()) != nullptr;
    });
    if (title == piece.children().end()) {
      return;
    }
    const auto place = static_cast<std::size_t>(title - piece.children().begin());
    auto name = piece.removeChild(title->get());
    name->setFlexGrow(1.0F);
    // No taller than the title, so the card keeps its size.
    button->setPadding(0.0F, Tokens::spaceP4 * m_scale);
    button->setControlHeight(Tokens::spaceP16 * m_scale);
    auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * m_scale, .fillWidth = true});
    line->addChild(std::move(name));
    line->addChild(std::move(button));
    piece.insertChildAt(place, std::move(line));
  }

  void RowPieces::line(Flex& group, const SettingEntry* row, std::string title, std::string_view glyph) const {
    if (row != nullptr) {
      add(group, pieces::line(glyph, std::move(title), m_factory.makeEntryControl(*row), m_scale), {row});
    }
  }

  void lead(Flex& row, std::string_view glyph, float scale) {
    lead(row, page_rows::symbol(glyph, Tokens::sizeSymbolInline * scale, ColorRole::Label2), scale);
  }

  void lead(Flex& row, std::unique_ptr<Node> picture, float scale) {
    Flex* line = &row;
    // A row with a control stacks its name over its caption: the symbol stands on the name's line.
    if (auto* copy = dynamic_cast<Flex*>(row.children().front().get());
        copy != nullptr && copy->direction() == FlexDirection::Vertical) {
      line = dynamic_cast<Flex*>(copy->children().front().get());
    }
    if (line != nullptr) {
      line->setGap(Tokens::spaceP12 * scale);
      line->insertChildAt(0, std::move(picture));
    }
  }

  bool RowPieces::opened(
      const OpenPart& parts, std::string_view key, std::initializer_list<const SettingEntry*> rows
  ) const {
    if (!parts.highlight.empty() && std::ranges::any_of(rows, [&](const SettingEntry* row) {
          return row != nullptr && settingEntryKey(*row) == parts.highlight;
        })) {
      *parts.open = std::string(key);
    }
    return *parts.open == key;
  }

  namespace {
    std::function<void()> toggle(const OpenPart& parts, std::string_view key) {
      return [open = parts.open, part = std::string(key), rebuild = parts.rebuild] {
        *open = *open == part ? std::string{} : part;
        rebuild();
      };
    }
  } // namespace

  std::unique_ptr<Node> RowPieces::more(const OpenPart& parts, std::string_view key, std::string name) const {
    return group::more(
        i18n::tr(*parts.open == key ? "settings.window.fewer" : "settings.window.more"), std::move(name), m_scale,
        toggle(parts, key)
    );
  }

  void RowPieces::part(
      Flex& card, const OpenPart& parts, std::string_view key, std::string title, std::string value,
      std::initializer_list<const SettingEntry*> rows, const std::function<void(Flex&)>& fill, std::string_view glyph
  ) const {
    if (std::ranges::all_of(rows, [](const SettingEntry* row) { return row == nullptr; })) {
      return;
    }
    const bool shows = opened(parts, key, rows);
    auto head = group::link(std::move(title), std::move(value), m_scale, toggle(parts, key));
    if (!glyph.empty()) {
      lead(*head, glyph, m_scale);
    }
    card.addChild(std::move(head));
    if (shows) {
      fill(card);
    }
  }

  std::unique_ptr<Flex> RowPieces::sliderRow(std::string title, pieces::Amount amount) const {
    constexpr const float& kSliderWidth = Tokens::componentSettingsSliderWide;
    auto slot = ui::row({.align = FlexAlign::Center, .width = kSliderWidth * m_scale});
    auto slider = pieces::amount(std::move(amount), m_scale);
    slider->setFlexGrow(1.0F);
    slot->addChild(std::move(slider));
    return group::row(std::move(title), std::move(slot), m_scale);
  }

  void RowPieces::control(Flex& card, const SettingEntry* row, std::string title) const {
    if (row != nullptr) {
      add(card, group::row(std::move(title), m_factory.makeEntryControl(*row), m_scale), {row});
    }
  }

  void RowPieces::words(
      Flex& card, const SettingEntry* row, std::string title, std::initializer_list<std::string_view> order,
      const Name& word
  ) const {
    if (row == nullptr) {
      return;
    }
    SelectSetting choices = std::get<SelectSetting>(row->control);
    std::ranges::stable_sort(choices.options, {}, [order](const SelectOption& option) {
      return std::ranges::find(order, option.value) - order.begin();
    });
    if (word) {
      for (SelectOption& option : choices.options) {
        option.label = word(option);
      }
    }
    choices.segmented = true;
    choices.tiles = false;
    add(card, group::row(std::move(title), m_factory.makeSelect(choices, row->path), m_scale), {row});
  }

  void RowPieces::amount(
      Flex& group, const SettingEntry* row, std::string title, std::unique_ptr<Node> low, std::unique_ptr<Node> high,
      pieces::Room room, double most
  ) const {
    if (row == nullptr) {
      return;
    }
    pieces::Amount amount = slider(*row, title, most);
    amount.low = std::move(low);
    amount.high = std::move(high);
    add(group, pieces::titled(std::move(title), pieces::amount(std::move(amount), m_scale), m_scale, room), {row});
  }

  pieces::Amount RowPieces::slider(const SettingEntry& row, std::string name, double most) const {
    pieces::Amount amount{.name = std::move(name), .low = nullptr, .high = nullptr, .moved = {}};
    if (const auto* range = std::get_if<SliderSetting>(&row.control)) {
      amount.value = range->value;
      amount.min = range->minValue;
      amount.max = range->maxValue;
      amount.step = range->step;
    } else {
      const auto& stepper = std::get<StepperSetting>(row.control);
      amount.value = stepper.value;
      amount.min = stepper.minValue;
      amount.max = stepper.maxValue;
      amount.step = stepper.step;
    }
    if (most > 0.0) {
      // A larger value from the config still stands at its place.
      amount.max = std::min(amount.max, std::max(most, amount.value));
    }
    amount.rest = [key = settingRowKey(row)](double value) { return held(key, value); };
    amount.commit = set(row);
    return amount;
  }

  std::function<void(std::string)> RowPieces::choose(const SettingEntry& row) const {
    return m_factory.selectCommit(std::get<SelectSetting>(row.control), row.path);
  }

  std::function<void(double)> RowPieces::set(const SettingEntry& row) const {
    const auto& calls = m_factory.context();
    const auto* slider = std::get_if<SliderSetting>(&row.control);
    const bool whole = slider == nullptr || slider->integerValue;
    return [setOne = calls.setOverride, setAll = calls.setOverrides, path = row.path, whole,
            linked = slider != nullptr ? slider->linkedCommit : nullptr](double value) {
      const ConfigOverrideValue stored =
          whole ? ConfigOverrideValue{static_cast<std::int64_t>(std::llround(value))} : ConfigOverrideValue{value};
      auto writes = linked ? linked(value) : std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>{};
      if (writes.empty()) {
        setOne(path, stored);
        return;
      }
      writes.insert(writes.begin(), {path, stored});
      setAll(std::move(writes));
    };
  }

  std::unique_ptr<Flex> RowPieces::pictures(
      const SettingEntry& row, std::initializer_list<std::string_view> order, Draw draw, Name name, float width,
      std::size_t columns
  ) const {
    const auto& select = std::get<SelectSetting>(row.control);
    std::vector<SelectOption> options = select.options;
    std::ranges::stable_sort(options, {}, [&](const SelectOption& option) {
      return std::ranges::find(order, option.value) - order.begin();
    });
    std::vector<pieces::PictureChoice> choices;
    for (const auto& option : options) {
      choices.push_back({
          .value = option.value,
          .label = name ? name(option) : option.label,
          .selected = option.value == select.selectedValue,
          .draw = [draw, value = option.value](float drawn) { return draw(value, drawn); },
      });
    }
    return pieces::pictures(std::move(choices), m_scale, choose(row), width, columns);
  }

  void RowPieces::buttons(Flex& group, SettingsSection section) const {
    for (const SettingEntry* row : m_rows) {
      const auto* button = std::get_if<ButtonSetting>(&row->control);
      if (button == nullptr || row->section != section || !row->path.empty()) {
        continue;
      }
      add(group,
          pieces::titled(
              row->title, pieces::note(row->subtitle, m_scale), m_scale, pieces::Room::Tight,
              page_rows::plainButton(button->label, ButtonVariant::Default, m_scale, button->action)
          ),
          {row});
    }
  }

  std::unique_ptr<Flex> RowPieces::several(const SettingEntry& row) const {
    const auto& setting = std::get<MultiSelectSetting>(row.control);
    const auto& calls = m_factory.context();
    std::vector<pieces::Chip> chips;
    for (const auto& option : setting.options) {
      const bool on = std::ranges::contains(setting.selectedValues, option.value);
      chips.push_back({
          .label = option.label,
          .on = on,
          .press = [set = calls.setOverride, path = row.path, setting, value = option.value, on] {
            auto chosen = setting.selectedValues;
            if (on) {
              if (setting.requireAtLeastOne && chosen.size() <= 1) {
                return;
              }
              std::erase(chosen, value);
            } else {
              chosen.push_back(value);
            }
            // In the options' order, or the ones left out where the config keeps those.
            std::vector<std::string> stored;
            for (const auto& known : setting.options) {
              if (std::ranges::contains(chosen, known.value) != setting.persistUnselected) {
                stored.push_back(known.value);
              }
            }
            set(path, stored);
          },
      });
    }
    return pieces::chips(std::move(chips), m_scale);
  }

} // namespace settings
