#include "shell/desktop/widget_setting_rows.h"

#include "core/files/directory_scanner.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "shell/color_spec_picker.h"
#include "shell/path_browse.h"
#include "ui/builders.h"
#include "ui/controls/input.h"
#include "ui/controls/list_editor.h"
#include "ui/controls/slider.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/dialogs/glyph_picker_dialog.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/number_text.h"
#include "widgets/setting_date.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <memory>
#include <optional>
#include <utility>

namespace desktop_settings {
  namespace {

    using Settings = WidgetSettings;

    // The number beside a slider.
    const float kValueWidth = Tokens::spaceP48 + Tokens::spaceP4;

    std::string getStr(const Settings& s, const std::string& key, const std::string& fallback = {}) {
      const auto it = s.find(key);
      if (it == s.end()) {
        return fallback;
      }
      if (const auto* v = std::get_if<std::string>(&it->second)) {
        return *v;
      }
      return fallback;
    }

    double getDouble(const Settings& s, const std::string& key, double fallback) {
      const auto it = s.find(key);
      if (it == s.end()) {
        return fallback;
      }
      if (const auto* v = std::get_if<double>(&it->second)) {
        return *v;
      }
      if (const auto* v = std::get_if<std::int64_t>(&it->second)) {
        return static_cast<double>(*v);
      }
      return fallback;
    }

    bool getBool(const Settings& s, const std::string& key, bool fallback) {
      const auto it = s.find(key);
      if (it == s.end()) {
        return fallback;
      }
      if (const auto* v = std::get_if<bool>(&it->second)) {
        return *v;
      }
      return fallback;
    }

    std::string settingValueAsString(
        const Settings& s, const std::string& key, const std::vector<settings::WidgetSettingSpec>& allSpecs
    ) {
      const auto it = s.find(key);
      if (it != s.end()) {
        if (const auto* vb = std::get_if<bool>(&it->second)) {
          return *vb ? "true" : "false";
        }
        if (const auto* vs = std::get_if<std::string>(&it->second)) {
          return *vs;
        }
      }
      for (const auto& spec : allSpecs) {
        if (spec.schema.key == key) {
          if (const auto* vb = std::get_if<bool>(&spec.schema.defaultValue)) {
            return *vb ? "true" : "false";
          }
          if (const auto* vs = std::get_if<std::string>(&spec.schema.defaultValue)) {
            return *vs;
          }
          break;
        }
      }
      return {};
    }

    // The controls have no text of their own: their row's label names them for assistive technology.
    void nameControls(Node& node, const std::string& name) {
      if (dynamic_cast<Select*>(&node) != nullptr) {
        node.setAccessible({.role = AccessibleRole::Button, .name = name, .actionName = "press"});
        return;
      }
      const Accessible* accessible = node.accessible();
      if (accessible != nullptr && accessibleRoleNeedsName(accessible->role) && accessibleName(node).empty()) {
        node.accessibleState().name = name;
      }
      for (const auto& child : node.children()) {
        nameControls(*child, name);
      }
    }

    std::unique_ptr<Flex>
    makeRow(const SettingRowContext& ctx, std::string_view labelText, std::unique_ptr<Node> control) {
      auto controlSlot = ui::row({
          .align = FlexAlign::Center,
          .justify = FlexJustify::End,
          .gap = Style::spaceSm * ctx.scale,
          .minWidth = 0.0F,
          .fillWidth = true,
          .flexGrow = ctx.controlGrow,
      });
      nameControls(*control, std::string(labelText));
      controlSlot->addChild(std::move(control));

      return ui::row(
          {
              .align = FlexAlign::Center,
              .gap = Style::spaceMd * ctx.scale,
              .minHeight = ctx.rowHeight * ctx.scale,
              .fillWidth = true,
          },
          ui::label({
              .text = std::string(labelText),
              .fontSize = Style::fontSizeCaption * ctx.scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .minWidth = 0.0F,
              .textAlign = TextAlign::Start,
              .ellipsize = TextEllipsize::End,
              .flexGrow = ctx.labelGrow,
          }),
          std::move(controlSlot)
      );
    }

    std::function<void()> settleOf(const SettingRowContext& ctx, const std::string& key) {
      return [settle = ctx.settle, key] {
        if (settle) {
          settle(key);
        }
      };
    }

    std::unique_ptr<Flex> makeSliderControl(
        double value, double minVal, double maxVal, double step, bool integerValue, const SettingRowContext& ctx,
        const std::string& key
    ) {
      // Whole steps read as whole numbers.
      const bool whole = integerValue || (step >= 1.0 && std::floor(step) == step);
      Input* valueInputPtr = nullptr;
      auto valueInput = ui::input({
          .out = &valueInputPtr,
          .value = settings::formatSliderValue(value, whole),
          .fontSize = Style::fontSizeCaption * ctx.scale,
          .controlHeight = Style::controlHeight * ctx.scale,
          .horizontalPadding = Style::spaceXs * ctx.scale,
          .textAlign = TextAlign::End,
          .width = kValueWidth * ctx.scale,
          .height = Style::controlHeight * ctx.scale,
      });

      Slider* sliderPtr = nullptr;
      auto slider = ui::slider({
          .out = &sliderPtr,
          .minValue = minVal,
          .maxValue = maxVal,
          .step = step,
          .value = value,
          .trackHeight = Style::sliderTrackHeight * ctx.scale,
          .thumbSize = Style::sliderThumbSize * ctx.scale,
          .controlHeight = Style::controlHeight * ctx.scale,
          .flexGrow = 1.0F,
          .onDragEnd = settleOf(ctx, key),
      });
      const auto apply = [change = ctx.change, integerValue, key](double val) {
        return integerValue ? change(key, static_cast<std::int64_t>(std::llround(val))) : change(key, val);
      };
      sliderPtr->setOnValueChanged([sliderPtr, valueInputPtr, whole, apply](double val) {
        valueInputPtr->setInvalid(false);
        valueInputPtr->setValue(settings::formatSliderValue(val, whole));
        if (const auto kept = apply(val); kept.has_value() && *kept != val) {
          sliderPtr->setValue(*kept);
        }
      });

      const auto commitInputText = [sliderPtr, valueInputPtr, minVal, maxVal, whole, apply,
                                    settle = settleOf(ctx, key)](const std::string& text) {
        const auto parsed = settings::parseDoubleInput(text);
        if (!parsed.has_value() || *parsed < minVal || *parsed > maxVal) {
          valueInputPtr->setInvalid(true);
          return;
        }
        valueInputPtr->setInvalid(false);
        if (text == settings::formatSliderValue(sliderPtr->value(), whole)) {
          return;
        }
        sliderPtr->setValue(*parsed);
        valueInputPtr->setValue(settings::formatSliderValue(sliderPtr->value(), whole));
        (void)apply(sliderPtr->value());
        settle();
      };

      valueInput->setOnChange([valueInputPtr](const std::string& /*text*/) { valueInputPtr->setInvalid(false); });
      valueInput->setOnSubmit([commitInputText](const std::string& text) { commitInputText(text); });
      valueInput->setOnFocusLoss([commitInputText, valueInputPtr] { commitInputText(valueInputPtr->value()); });

      return ui::row(
          {
              .align = FlexAlign::Center,
              .gap = Style::spaceSm * ctx.scale,
              .fillWidth = true,
              .flexGrow = 1.0F,
          },
          std::move(slider), std::move(valueInput)
      );
    }

    std::unique_ptr<Flex> makeToggleRow(
        std::string_view labelText, const std::string& key, bool fallback, const Settings& s,
        const SettingRowContext& ctx
    ) {
      return makeRow(
          ctx, labelText,
          ui::toggle({
              .checked = getBool(s, key, fallback),
              .scale = ctx.scale,
              .onChange =
                  [change = ctx.change, settle = settleOf(ctx, key), key](bool checked) {
                    change(key, checked);
                    settle();
                  },
          })
      );
    }

    std::unique_ptr<Flex> makeSliderRow(
        std::string_view labelText, const std::string& key, double fallback, double minVal, double maxVal, double step,
        const Settings& s, const SettingRowContext& ctx
    ) {
      return makeRow(
          ctx, labelText, makeSliderControl(getDouble(s, key, fallback), minVal, maxVal, step, false, ctx, key)
      );
    }

    // Integer-valued slider: commits std::int64_t so the stored value matches the
    // schema's Int type (plugin manifest int settings).
    std::unique_ptr<Flex> makeIntSliderRow(
        std::string_view labelText, const std::string& key, double fallback, double minVal, double maxVal, double step,
        const Settings& s, const SettingRowContext& ctx
    ) {
      return makeRow(
          ctx, labelText,
          makeSliderControl(getDouble(s, key, fallback), minVal, maxVal, std::max(1.0, step), true, ctx, key)
      );
    }

    std::unique_ptr<Flex> makeStepperRow(
        std::string_view labelText, const std::string& key, int fallback, int minVal, int maxVal, int step,
        const std::optional<std::string>& valueSuffix, const Settings& s, const SettingRowContext& ctx
    ) {
      // A plugin manifest may declare minValue > maxValue; order the range so both
      // the clamp and the stepper below get a valid [min, max].
      if (maxVal < minVal) {
        std::swap(minVal, maxVal);
      }
      const int currentValue =
          std::clamp(static_cast<int>(std::llround(getDouble(s, key, static_cast<double>(fallback)))), minVal, maxVal);
      return makeRow(
          ctx, labelText,
          ui::stepper({
              .minValue = minVal,
              .maxValue = maxVal,
              .step = std::max(1, step),
              .value = currentValue,
              .scale = ctx.scale,
              .valueSuffix = valueSuffix,
              .flexGrow = 1.0F,
              .onValueCommitted =
                  [change = ctx.change, settle = settleOf(ctx, key), key](int value) {
                    change(key, static_cast<std::int64_t>(value));
                    settle();
                  },
          })
      );
    }

    std::unique_ptr<Flex> makeColorSpecRow(
        std::string_view labelText, const std::string& key, const std::string& fallbackValue, const Settings& s,
        const SettingRowContext& ctx
    ) {
      settings::ColorSpecSelectOptions options{
          .roles = {},
          .selectedValue = getStr(s, key, fallbackValue),
          .allowNone = false,
          .allowCustomColor = true,
          .noneLabel = {},
          .fontSize = Style::fontSizeBody * ctx.scale,
          .controlHeight = Style::controlHeight * ctx.scale,
          .glyphSize = Style::fontSizeCaption * ctx.scale,
          .flexGrow = true,
      };
      auto select = settings::makeColorSpecSelect(
          std::move(options),
          [change = ctx.change, settle = settleOf(ctx, key), key](std::string value) {
            change(key, std::move(value));
            settle();
          },
          [] {}
      );
      return makeRow(ctx, labelText, std::move(select));
    }

    std::unique_ptr<Flex> makeGlyphRow(
        std::string_view labelText, const std::string& key, const std::string& value, const SettingRowContext& ctx
    ) {
      Input* inputPtr = nullptr;
      // Lives as long as the row: a dialog may answer after the row is gone.
      const auto shown = std::make_shared<char>();
      auto input = ui::input({
          .out = &inputPtr,
          .value = value,
          .fontSize = Style::fontSizeBody * ctx.scale,
          .controlHeight = Style::controlHeight * ctx.scale,
          .flexGrow = 1.0F,
          .onChange = [change = ctx.change, key](const std::string& val) { change(key, val); },
          .onFocusLoss = settleOf(ctx, key),
      });
      auto picker = ui::button({
          .glyph = "apps",
          .name = i18n::tr("ui.dialogs.glyph-picker.title"),
          .glyphSize = Style::fontSizeBody * ctx.scale,
          .variant = ButtonVariant::Default,
          .minWidth = Style::controlHeight * ctx.scale,
          .minHeight = Style::controlHeight * ctx.scale,
          .paddingV = Style::spaceXs * ctx.scale,
          .paddingH = Style::spaceSm * ctx.scale,
          .onClick =
              [change = ctx.change, settle = settleOf(ctx, key), key, inputPtr, shown] {
                GlyphPickerDialogOptions options;
                if (!inputPtr->value().empty()) {
                  options.initialGlyph = inputPtr->value();
                }
                (void)GlyphPickerDialog::open(
                    std::move(options),
                    [change, settle, key, inputPtr,
                     row = std::weak_ptr<char>(shown)](std::optional<GlyphPickerResult> result) {
                      if (!result.has_value()) {
                        return;
                      }
                      change(key, result->name);
                      settle();
                      if (!row.expired()) {
                        inputPtr->setValue(result->name);
                      }
                    }
                );
              },
      });
      auto row = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * ctx.scale,
          .fillWidth = true,
          .flexGrow = 1.0F,
      });
      row->addChild(std::move(input));
      row->addChild(std::move(picker));
      return makeRow(ctx, labelText, std::move(row));
    }

    std::unique_ptr<Flex> makeInputRow(
        std::string_view labelText, const std::string& key, const std::string& value, const std::string& placeholder,
        const SettingRowContext& ctx
    ) {
      return makeRow(
          ctx, labelText,
          ui::input({
              .value = value,
              .placeholder = placeholder,
              .fontSize = Style::fontSizeBody * ctx.scale,
              .controlHeight = Style::controlHeight * ctx.scale,
              .flexGrow = 1.0F,
              .onChange = [change = ctx.change, key](const std::string& val) { change(key, val); },
              .onFocusLoss = settleOf(ctx, key),
          })
      );
    }

    std::unique_ptr<Flex> makeStringListRow(
        std::string_view labelText, const std::string& key, std::vector<std::string> items, const SettingRowContext& ctx
    ) {

      auto row = ui::column({.align = FlexAlign::Stretch, .gap = Style::spaceXs * ctx.scale, .fillWidth = true});
      row->addChild(ui::label({
          .text = std::string(labelText),
          .fontSize = Style::fontSizeCaption * ctx.scale,
          .color = colorSpecFromRole(ColorRole::Label2),
      }));

      auto listEditor = std::make_unique<ListEditor>();
      listEditor->setAddPlaceholder(i18n::tr("settings.controls.list.add-entry-placeholder"));
      listEditor->setItems(items);
      listEditor->setOnAddRequested([change = ctx.change, settle = settleOf(ctx, key), key,
                                     items](std::string value) mutable {
        if (value.empty()) {
          return;
        }
        items.push_back(std::move(value));
        change(key, items);
        settle();
      });
      listEditor->setOnRemoveRequested([change = ctx.change, settle = settleOf(ctx, key), key,
                                        items](std::size_t index) mutable {
        if (index >= items.size()) {
          return;
        }
        items.erase(items.begin() + static_cast<std::ptrdiff_t>(index));
        change(key, items);
        settle();
      });
      listEditor->setReorderTooltip(i18n::tr("settings.controls.list.drag"));
      listEditor->setOnMoveRequested([change = ctx.change, settle = settleOf(ctx, key), key,
                                      items](ReorderDrag::Move move) mutable {
        if (applyReorder(items, move)) {
          change(key, items);
          settle();
        }
      });
      row->addChild(std::move(listEditor));
      return row;
    }

    std::unique_ptr<Flex> makeStringMapRow(
        std::string_view labelText, const std::string& key, WidgetSettingStringMap entries, const SettingRowContext& ctx
    ) {
      auto rows = ui::column({.gap = Style::spaceSm * ctx.scale, .fillWidth = true, .flexGrow = 1.0F});
      std::vector<std::string> keys;
      keys.reserve(entries.size());
      for (const auto& entry : entries) {
        keys.push_back(entry.first);
      }
      std::ranges::sort(keys);

      for (const auto& entryKey : keys) {
        const std::string entryValue = entries.at(entryKey);
        auto row = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * ctx.scale, .fillWidth = true});
        row->addChild(ui::input({
            .value = entryKey,
            .placeholder = i18n::tr("settings.widgets.map-placeholders.key"),
            .controlHeight = Style::controlHeight * ctx.scale,
            .flexGrow = 1.0F,
            .onSubmit =
                [change = ctx.change, settle = settleOf(ctx, key), key, entries, oldKey = entryKey,
                 entryValue](const std::string& newKey) mutable {
                  if (newKey.empty() || newKey == oldKey) {
                    return;
                  }
                  entries.erase(oldKey);
                  entries.insert_or_assign(newKey, entryValue);
                  change(key, entries);
                  settle();
                },
            .submitOnFocusLoss = true,
        }));
        row->addChild(ui::label({
            .text = "->",
            .fontSize = Style::fontSizeCaption * ctx.scale,
            .color = colorSpecFromRole(ColorRole::Label2),
        }));
        row->addChild(ui::input({
            .value = entryValue,
            .placeholder = i18n::tr("settings.widgets.map-placeholders.value"),
            .controlHeight = Style::controlHeight * ctx.scale,
            .flexGrow = 1.0F,
            .onSubmit =
                [change = ctx.change, settle = settleOf(ctx, key), key, entries,
                 entryKey](const std::string& newValue) mutable {
                  if (newValue.empty()) {
                    entries.erase(entryKey);
                  } else {
                    entries.insert_or_assign(entryKey, newValue);
                  }
                  change(key, entries);
                  settle();
                },
            .submitOnFocusLoss = true,
        }));
        row->addChild(ui::button({
            .glyph = "close",
            .name = i18n::tr("settings.app-picker.remove"),
            .glyphSize = Style::fontSizeCaption * ctx.scale,
            .variant = ButtonVariant::Ghost,
            .minWidth = Style::controlHeight * ctx.scale,
            .minHeight = Style::controlHeight * ctx.scale,
            .onClick =
                [change = ctx.change, settle = settleOf(ctx, key), key, entries, entryKey] mutable {
                  entries.erase(entryKey);
                  change(key, entries);
                  settle();
                },
        }));
        rows->addChild(std::move(row));
      }

      Input* keyInput = nullptr;
      Input* valueInput = nullptr;
      auto addRow = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * ctx.scale, .fillWidth = true});
      addRow->addChild(ui::input({
          .out = &keyInput,
          .placeholder = i18n::tr("settings.widgets.map-placeholders.key"),
          .controlHeight = Style::controlHeight * ctx.scale,
          .flexGrow = 1.0F,
      }));
      addRow->addChild(ui::label({
          .text = "->",
          .fontSize = Style::fontSizeCaption * ctx.scale,
          .color = colorSpecFromRole(ColorRole::Label2),
      }));
      addRow->addChild(ui::input({
          .out = &valueInput,
          .placeholder = i18n::tr("settings.widgets.map-placeholders.value"),
          .controlHeight = Style::controlHeight * ctx.scale,
          .flexGrow = 1.0F,
      }));
      addRow->addChild(ui::button({
          .glyph = "add",
          .name = i18n::tr("common.actions.add"),
          .glyphSize = Style::fontSizeCaption * ctx.scale,
          .variant = ButtonVariant::Ghost,
          .minWidth = Style::controlHeight * ctx.scale,
          .minHeight = Style::controlHeight * ctx.scale,
          .onClick =
              [change = ctx.change, settle = settleOf(ctx, key), key, entries = std::move(entries), keyInput,
               valueInput] mutable {
                if (keyInput == nullptr
                    || valueInput == nullptr
                    || keyInput->value().empty()
                    || valueInput->value().empty()) {
                  return;
                }
                entries.insert_or_assign(keyInput->value(), valueInput->value());
                change(key, entries);
                settle();
              },
      }));
      rows->addChild(std::move(addRow));
      return makeRow(ctx, labelText, std::move(rows));
    }

    std::unique_ptr<Flex> makePathPickerRow(
        std::string_view labelText, const std::string& key, const std::string& value, PathBrowseKind kind,
        std::vector<std::string> extensions, const SettingRowContext& ctx
    ) {
      Input* inputPtr = nullptr;
      // Lives as long as the row: a dialog may answer after the row is gone.
      const auto shown = std::make_shared<char>();
      auto input = ui::input({
          .out = &inputPtr,
          .value = value,
          .fontSize = Style::fontSizeBody * ctx.scale,
          .controlHeight = Style::controlHeight * ctx.scale,
          .flexGrow = 1.0F,
          .onChange = [change = ctx.change, key](const std::string& path) { change(key, path); },
          .onFocusLoss = settleOf(ctx, key),
      });
      const bool selectFolder = kind == PathBrowseKind::Folder;
      auto browse = ui::button({
          .glyph = selectFolder ? "folder" : "file-text",
          .glyphSize = Style::fontSizeBody * ctx.scale,
          .variant = ButtonVariant::Default,
          .tooltip = selectFolder ? i18n::tr("settings.controls.path-browse.folder-title")
                                  : i18n::tr("settings.controls.path-browse.file-title"),
          .minWidth = Style::controlHeight * ctx.scale,
          .minHeight = Style::controlHeight * ctx.scale,
          .paddingV = Style::spaceXs * ctx.scale,
          .paddingH = Style::spaceSm * ctx.scale,
          .onClick =
              [change = ctx.change, settle = settleOf(ctx, key), key, inputPtr, shown, kind, selectFolder,
               extensions = std::move(extensions)] {
                FileDialogOptions options;
                options.mode = selectFolder ? FileDialogMode::SelectFolder : FileDialogMode::Open;
                options.defaultViewMode = FileDialogViewMode::List;
                options.title = selectFolder ? i18n::tr("settings.controls.path-browse.folder-title")
                                             : i18n::tr("settings.controls.path-browse.file-title");
                if (!selectFolder) {
                  options.extensions = extensions;
                }
                applyPathDialogStartValue(options, inputPtr->value(), kind);
                (void)FileDialog::open(
                    std::move(options),
                    [change, settle, key, inputPtr,
                     row = std::weak_ptr<char>(shown)](std::optional<std::filesystem::path> result) {
                      if (!result.has_value()) {
                        return;
                      }
                      if (!row.expired()) {
                        inputPtr->setValue(result->string());
                      }
                      change(key, result->string());
                      settle();
                    }
                );
              },
      });
      auto control = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * ctx.scale,
          .fillWidth = true,
          .flexGrow = 1.0F,
      });
      control->addChild(std::move(input));
      control->addChild(std::move(browse));
      return makeRow(ctx, labelText, std::move(control));
    }

    std::unique_ptr<Flex>
    makeFilePickerRow(std::string_view labelText, const std::string& key, const SettingRowContext& ctx) {
      return makeRow(
          ctx, labelText,
          ui::button({
              .text = i18n::tr("desktop-widgets.editor.settings.change-image"),
              .variant = ButtonVariant::Default,
              .flexGrow = 1.0F,
              .onClick =
                  [change = ctx.change, settle = settleOf(ctx, key), key] {
                    FileDialogOptions options;
                    options.mode = FileDialogMode::Open;
                    options.title = i18n::tr("desktop-widgets.editor.dialogs.select-sticker-image");
                    options.extensions = DirectoryScanner::imageExtensionFilter(true);
                    (void)FileDialog::open(
                        std::move(options),
                        [change, settle, key](std::optional<std::filesystem::path> result) {
                          if (result) {
                            change(key, result->string());
                            settle();
                          }
                        }
                    );
                  },
          })
      );
    }

    std::unique_ptr<Flex> makeSelectRow(
        std::string_view labelText, const std::string& key,
        const std::vector<settings::WidgetSettingSelectOption>& options, const std::string& currentValue,
        bool literalLabels, const SettingRowContext& ctx
    ) {
      std::vector<std::string> labels;
      std::vector<std::string> values;
      labels.reserve(options.size());
      values.reserve(options.size());
      std::size_t selectedIndex = 0;

      for (std::size_t i = 0; i < options.size(); ++i) {
        labels.push_back(literalLabels ? options[i].labelKey : i18n::tr(options[i].labelKey));
        values.emplace_back(options[i].value);
        if (options[i].value == currentValue) {
          selectedIndex = i;
        }
      }

      return makeRow(
          ctx, labelText,
          ui::select({
              .options = std::move(labels),
              .selectedIndex = selectedIndex,
              .fontSize = Style::fontSizeBody * ctx.scale,
              .controlHeight = Style::controlHeight * ctx.scale,
              .flexGrow = 1.0F,
              .onSelectionChanged =
                  [change = ctx.change, settle = settleOf(ctx, key), key,
                   values = std::move(values)](std::size_t index, std::string_view) {
                    if (index < values.size()) {
                      change(key, values[index]);
                      settle();
                    }
                  },
          })
      );
    }

    // Day, month and year under the label. A day without a value shows today and is set by the first choice.
    std::unique_ptr<Flex> makeDateRow(
        std::string_view labelText, const std::string& key, const std::string& value, const SettingRowContext& ctx
    ) {
      using namespace std::chrono;
      const std::time_t raw = system_clock::to_time_t(system_clock::now());
      std::tm now{};
      localtime_r(&raw, &now);
      const int thisYear = now.tm_year + 1900;
      const year_month_day today{
          year{thisYear}, month{static_cast<unsigned>(now.tm_mon + 1)}, day{static_cast<unsigned>(now.tm_mday)}
      };

      struct State {
        year_month_day date;
        Select* day = nullptr;
      };
      auto state = std::make_shared<State>(settings::parseSettingDate(value).value_or(today));
      const auto pick = [&ctx, &key, state](std::function<year_month_day(year_month_day, unsigned)> change) {
        return [state, change = std::move(change), set = ctx.change, settle = settleOf(ctx, key),
                key](std::size_t index, std::string_view) {
          year_month_day date = change(state->date, static_cast<unsigned>(index));
          if (!date.ok()) {
            date = date.year() / date.month() / last;
          }
          state->date = date;
          state->day->setSelectedIndex(static_cast<unsigned>(date.day()) - 1);
          set(key, settings::settingDateText(date));
          settle();
        };
      };
      const auto choice = [&ctx, &labelText](
                              std::vector<std::string> options, std::size_t selected, const char* part, float grow,
                              std::function<void(std::size_t, std::string_view)> onPick
                          ) {
        auto select = ui::select({
            .options = std::move(options),
            .selectedIndex = selected,
            .fontSize = Style::fontSizeBody * ctx.scale,
            .controlHeight = Style::controlHeight * ctx.scale,
            .flexGrow = grow,
            .onSelectionChanged = std::move(onPick),
        });
        nameControls(*select, std::string(labelText) + ", " + i18n::tr(part));
        return select;
      };

      std::vector<std::string> days;
      for (int i = 1; i <= 31; ++i) {
        days.push_back(std::to_string(i));
      }
      std::vector<std::string> months;
      for (int i = 0; i < 12; ++i) {
        std::tm tm{};
        tm.tm_mon = i;
        tm.tm_mday = 1;
        std::array<char, 64> buffer{};
        const std::size_t length = std::strftime(buffer.data(), buffer.size(), "%b", &tm);
        months.emplace_back(buffer.data(), length);
      }
      // Far enough back for a birthday, and on for whatever is planned.
      const int firstYear = std::min(thisYear - 100, static_cast<int>(state->date.year()));
      const int lastYear = std::max(thisYear + 30, static_cast<int>(state->date.year()));
      std::vector<std::string> years;
      for (int i = firstYear; i <= lastYear; ++i) {
        years.push_back(std::to_string(i));
      }

      auto dayChoice = choice(
          std::move(days), static_cast<unsigned>(state->date.day()) - 1, "desktop-widgets.style.date-day", 1.0F,
          pick([](year_month_day date, unsigned index) { return date.year() / date.month() / day{index + 1}; })
      );
      state->day = dayChoice.get();
      return ui::column(
          {.align = FlexAlign::Stretch, .gap = Style::spaceXs * ctx.scale, .fillWidth = true},
          ui::label({
              .text = std::string(labelText),
              .fontSize = Style::fontSizeCaption * ctx.scale,
              .color = colorSpecFromRole(ColorRole::Label2),
          }),
          ui::row(
              {.align = FlexAlign::Center, .gap = Style::spaceSm * ctx.scale, .fillWidth = true}, std::move(dayChoice),
              choice(
                  std::move(months), static_cast<unsigned>(state->date.month()) - 1, "desktop-widgets.style.date-month",
                  1.0F,
                  pick([](year_month_day date, unsigned index) { return date.year() / month{index + 1} / date.day(); })
              ),
              choice(
                  std::move(years), static_cast<std::size_t>(static_cast<int>(state->date.year()) - firstYear),
                  "desktop-widgets.style.date-year", 1.0F, pick([firstYear](year_month_day date, unsigned index) {
                    return year{firstYear + static_cast<int>(index)} / date.month() / date.day();
                  })
              )
          )
      );
    }

    std::unique_ptr<Flex> makeSegmentedRow(
        std::string_view labelText, const std::string& key,
        const std::vector<settings::WidgetSettingSelectOption>& options, const std::string& currentValue,
        const SettingRowContext& ctx
    ) {
      std::vector<std::string> values;
      values.reserve(options.size());
      std::size_t selectedIndex = 0;

      std::vector<ui::SegmentedOption> segmentOptions;
      segmentOptions.reserve(options.size());
      for (std::size_t i = 0; i < options.size(); ++i) {
        segmentOptions.push_back({
            .label = i18n::tr(options[i].labelKey),
        });
        values.emplace_back(options[i].value);
        if (options[i].value == currentValue) {
          selectedIndex = i;
        }
      }
      return makeRow(
          ctx, labelText,
          ui::segmented({
              .options = std::move(segmentOptions),
              .selectedIndex = selectedIndex,
              .scale = ctx.scale,
              .onChange =
                  [change = ctx.change, settle = settleOf(ctx, key), key,
                   values = std::move(values)](std::size_t index) {
                    if (index < values.size()) {
                      change(key, values[index]);
                      settle();
                    }
                  },
          })
      );
    }

  } // namespace

  bool settingRowShows(
      const settings::WidgetSettingSpec& spec, const Settings& s,
      const std::vector<settings::WidgetSettingSpec>& allSpecs
  ) {
    if (!spec.visibleWhen.has_value()) {
      return true;
    }
    auto matches = [&](const std::string& key, const std::vector<std::string>& values) {
      const auto current = settingValueAsString(s, key, allSpecs);
      return std::ranges::contains(values, current);
    };
    for (const auto& cond : spec.visibleWhen->all) {
      if (!matches(cond.key, cond.values)) {
        return false;
      }
    }
    if (spec.visibleWhen->any.empty()) {
      return true;
    }
    return std::ranges::any_of(spec.visibleWhen->any, [&](const auto& cond) { return matches(cond.key, cond.values); });
  }

  bool anySettingRowShows(const std::vector<settings::WidgetSettingSpec>& specs, const Settings& s) {
    return std::ranges::any_of(specs, [&](const auto& spec) { return settingRowShows(spec, s, specs); });
  }

  bool settingRowsDependOn(const std::vector<settings::WidgetSettingSpec>& specs, std::string_view key) {
    const auto names = [&](const auto& conditions) {
      return std::ranges::any_of(conditions, [&](const auto& condition) { return condition.key == key; });
    };
    return std::ranges::any_of(specs, [&](const auto& spec) {
      return spec.visibleWhen.has_value() && (names(spec.visibleWhen->any) || names(spec.visibleWhen->all));
    });
  }

  void addSettingRows(
      Flex& content, const std::vector<settings::WidgetSettingSpec>& specs, const Settings& s,
      const SettingRowContext& ctx
  ) {
    for (const auto& spec : specs) {
      if (!settingRowShows(spec, s, specs)) {
        continue;
      }
      // Plugin manifest specs carry literal labels; built-in specs carry i18n keys.
      const auto label = !spec.literalLabel.empty() ? spec.literalLabel : i18n::tr(spec.labelKey);

      switch (spec.control) {
      case settings::WidgetControlKind::Bool: {
        const auto* defVal = std::get_if<bool>(&spec.schema.defaultValue);
        content.addChild(makeToggleRow(label, spec.schema.key, defVal != nullptr ? *defVal : false, s, ctx));
        break;
      }

      case settings::WidgetControlKind::Int: {
        const auto* defVal = std::get_if<std::int64_t>(&spec.schema.defaultValue);
        const int fallback = static_cast<int>(defVal != nullptr ? *defVal : 0);
        const int minVal = static_cast<int>(std::lround(spec.schema.minValue.value_or(0.0)));
        const int maxVal = static_cast<int>(std::lround(spec.schema.maxValue.value_or(std::max(fallback, 100))));
        const int step = static_cast<int>(std::max(1.0, spec.schema.step.value_or(1.0)));
        if (spec.stepper) {
          const std::optional<std::string> suffix =
              spec.valueSuffix.empty() ? std::nullopt : std::optional<std::string>{spec.valueSuffix};
          content.addChild(makeStepperRow(label, spec.schema.key, fallback, minVal, maxVal, step, suffix, s, ctx));
        } else {
          content.addChild(
              makeIntSliderRow(label, spec.schema.key, static_cast<double>(fallback), minVal, maxVal, step, s, ctx)
          );
        }
        break;
      }

      case settings::WidgetControlKind::Double: {
        const auto* defVal = std::get_if<double>(&spec.schema.defaultValue);
        const double fallback = defVal != nullptr ? *defVal : 0.0;
        const double minVal = spec.schema.minValue.value_or(0.0);
        const double maxVal = spec.schema.maxValue.value_or(1.0);
        content.addChild(
            makeSliderRow(label, spec.schema.key, fallback, minVal, maxVal, spec.schema.step.value_or(1.0), s, ctx)
        );
        break;
      }

      case settings::WidgetControlKind::StringList: {
        const auto* defaultValue = std::get_if<std::vector<std::string>>(&spec.schema.defaultValue);
        std::vector<std::string> value = defaultValue != nullptr ? *defaultValue : std::vector<std::string>{};
        if (const auto it = s.find(spec.schema.key); it != s.end()) {
          if (const auto* configured = std::get_if<std::vector<std::string>>(&it->second)) {
            value = *configured;
          }
        }
        content.addChild(makeStringListRow(label, spec.schema.key, std::move(value), ctx));
        break;
      }

      case settings::WidgetControlKind::StringMap: {
        const auto* defaultValue = std::get_if<WidgetSettingStringMap>(&spec.schema.defaultValue);
        WidgetSettingStringMap value = defaultValue != nullptr ? *defaultValue : WidgetSettingStringMap{};
        if (const auto it = s.find(spec.schema.key); it != s.end()) {
          if (const auto* configured = std::get_if<WidgetSettingStringMap>(&it->second)) {
            value = *configured;
          }
        }
        content.addChild(makeStringMapRow(label, spec.schema.key, std::move(value), ctx));
        break;
      }

      case settings::WidgetControlKind::String: {
        const auto* defVal = std::get_if<std::string>(&spec.schema.defaultValue);
        const std::string fallback = defVal != nullptr ? *defVal : std::string{};
        if (spec.schema.key == "image_path") {
          content.addChild(makeFilePickerRow(label, spec.schema.key, ctx));
        } else {
          content.addChild(makeInputRow(label, spec.schema.key, getStr(s, spec.schema.key, fallback), fallback, ctx));
        }
        break;
      }

      case settings::WidgetControlKind::File:
      case settings::WidgetControlKind::Folder: {
        const auto* defVal = std::get_if<std::string>(&spec.schema.defaultValue);
        const std::string fallback = defVal != nullptr ? *defVal : std::string{};
        const PathBrowseKind kind =
            spec.control == settings::WidgetControlKind::Folder ? PathBrowseKind::Folder : PathBrowseKind::File;
        content.addChild(
            makePathPickerRow(label, spec.schema.key, getStr(s, spec.schema.key, fallback), kind, spec.extensions, ctx)
        );
        break;
      }

      case settings::WidgetControlKind::Date:
        content.addChild(makeDateRow(label, spec.schema.key, getStr(s, spec.schema.key), ctx));
        break;

      case settings::WidgetControlKind::Glyph: {
        const auto* defVal = std::get_if<std::string>(&spec.schema.defaultValue);
        const std::string fallback = defVal != nullptr ? *defVal : std::string{};
        content.addChild(makeGlyphRow(label, spec.schema.key, getStr(s, spec.schema.key, fallback), ctx));
        break;
      }

      case settings::WidgetControlKind::Select: {
        const auto* defVal = std::get_if<std::string>(&spec.schema.defaultValue);
        const std::string fallback = defVal != nullptr ? *defVal : std::string{};
        const std::string currentValue = getStr(s, spec.schema.key, fallback);
        if (spec.segmented) {
          content.addChild(makeSegmentedRow(label, spec.schema.key, spec.options, currentValue, ctx));
        } else {
          content.addChild(makeSelectRow(label, spec.schema.key, spec.options, currentValue, spec.literalLabels, ctx));
        }
        break;
      }

      case settings::WidgetControlKind::ColorSpec: {
        const auto* defVal = std::get_if<std::string>(&spec.schema.defaultValue);
        content.addChild(makeColorSpecRow(label, spec.schema.key, defVal != nullptr ? *defVal : std::string{}, s, ctx));
        break;
      }

      default:
        break;
      }
      if (!spec.note.empty()) {
        content.addChild(ui::label({
            .text = spec.note,
            .fontSize = Tokens::typeFootnote.size * ctx.scale,
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxLines = 3,
        }));
      }
    }
  }

} // namespace desktop_settings
