#include "shell/settings/settings_content.h"

#include "compositors/settings_control.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "i18n/i18n.h"
#include "net/url_open.h"
#include "notification/notification_filter.h"
#include "render/scene/input_area.h"
#include "shell/dock/pinned_apps.h"
#include "shell/settings/bar_widget_editor.h"
#include "shell/settings/idle_times.h"
#include "shell/settings/notification_apps.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/settings_control_factory.h"
#include "system/desktop_entry.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/list_editor.h"
#include "ui/controls/reorder_controller.h"
#include "ui/controls/segmented.h"
#include "ui/controls/select.h"
#include "ui/controls/toggle.h"
#include "ui/dialogs/glyph_picker_dialog.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace settings {
  namespace {

    bool isDockLauncherIconPath(const std::vector<std::string>& path) {
      return path.size() == 2 && path[0] == "dock" && path[1] == "launcher_icon";
    }

    std::string zoomFootnote(const SettingsControl& compositor) {
      const std::string toggle = shortcutFor(compositor, "zoom-toggle");
      const std::string in = shortcutFor(compositor, "zoom-in");
      const std::string out = shortcutFor(compositor, "zoom-out");
      if (in.empty() || out.empty()) {
        return toggle.empty() ? std::string{}
                              : i18n::tr("settings.accessibility.zoom-toggle-footnote", "toggle", toggle);
      }
      return toggle.empty()
          ? i18n::tr("settings.accessibility.zoom-level-footnote", "in", in, "out", out)
          : i18n::tr("settings.accessibility.zoom-footnote", "toggle", toggle, "in", in, "out", out);
    }

    // Under the cards of the speech pages, with the shortcut as it is bound now.
    std::string speechFootnote(const SettingEntry& entry, const SettingsControl* compositor) {
      const auto withKey = [compositor](const char* action, const char* bound, const char* unbound) {
        const std::string key = compositor != nullptr ? shortcutFor(*compositor, action) : std::string();
        if (!key.empty()) {
          return i18n::tr(bound, "key", key);
        }
        return unbound != nullptr ? i18n::tr(unbound) : std::string();
      };
      if (entry.group == "read-aloud") {
        return withKey("shell:read-aloud", "settings.accessibility.read-footnote", nullptr);
      }
      if (entry.group == "captions") {
        return withKey(
            "shell:captions-toggle", "settings.accessibility.captions-footnote",
            "settings.accessibility.captions-private-footnote"
        );
      }
      if (entry.group == "voice-typing") {
        return withKey(
            "shell:dictate-toggle", "settings.accessibility.typing-footnote",
            "settings.accessibility.typing-private-footnote"
        );
      }
      if (entry.group == "speech-languages" || entry.group == "typing-languages") {
        return i18n::tr("settings.accessibility.languages-footnote");
      }
      return {};
    }

  } // namespace

  BarWidgetEditorContext makeBarWidgetEditorContext(SettingsControlFactory& factory) {
    const SettingsContentContext& ctx = factory.context();
    return BarWidgetEditorContext{
        .config = ctx.config,
        .configService = ctx.configService,
        .scale = ctx.scale,
        .showAdvanced = true,
        .batteryDeviceOptions = ctx.batteryDeviceOptions,
        .editingWidgetName = ctx.editingWidgetName,
        .editingCapsuleGroupId = ctx.editingCapsuleGroupId,
        .pendingDeleteWidgetSettingPath = ctx.pendingDeleteWidgetSettingPath,
        .renamingWidgetName = ctx.renamingWidgetName,
        .makeGestureActionRow = [&factory](
                                    const GestureActionSetting& setting, const std::string& title,
                                    const std::vector<std::string>& path
                                ) { return factory.makeGestureActionRow(setting, title, path); },
        .pendingGestureKey = ctx.pendingGestureKey,
        .pendingGestureVerb = ctx.pendingGestureVerb,
        .actionsExpandedFor = ctx.actionsExpandedFor,
        .actionCatalog = ctx.actionCatalog,
        .requestRebuild = ctx.requestRebuild,
        .resetContentScroll = ctx.resetContentScroll,
        .setScrollTarget = ctx.setScrollTarget,
        .focusArea = ctx.focusArea,
        .openWidgetAddPopup = ctx.openBarWidgetAddPopup,
        .setOverride = ctx.setOverride,
        .setOverrides = ctx.setOverrides,
        .clearOverride = ctx.clearOverride,
        .clearOverrides = ctx.clearOverrides,
        .resetBarLane = ctx.resetBarLane,
        .renameWidgetInstance = ctx.renameWidgetInstance,
        .closeHostedEditor = ctx.closeHostedEditor,
        .confirmDelete = ctx.confirmDelete,
        .openWidgetInspector = ctx.openWidgetInspectorEditor,
        .openCapsuleGroupInspector = ctx.openCapsuleGroupEditor,
        .makeResetButton = [&factory](const std::vector<std::string>& path) { return factory.makeResetButton(path); },
        .makeResetActionButton = [&factory](
                                     const std::vector<std::string>& path, std::function<void()> action
                                 ) { return factory.makeResetButton(path, std::move(action)); },
        .makeRow = [&factory](
                       Flex& section, const SettingEntry& entry, std::unique_ptr<Node> control
                   ) { factory.makeRow(section, entry, std::move(control)); },
        .makeToggle = [&factory](bool checked, const std::vector<std::string>& path, std::optional<bool> clearWhenValue)
            -> std::unique_ptr<Node> { return factory.makeToggle(checked, true, path, clearWhenValue); },
        .makeSelect = [&factory](const SelectSetting& setting, const std::vector<std::string>& path)
            -> std::unique_ptr<Node> { return factory.makeSelect(setting, path); },
        .makeSlider = [&factory](
                          double value, double minValue, double maxValue, double step,
                          const std::vector<std::string>& path, bool integerValue
                      ) -> std::unique_ptr<Node> {
          return factory.makeSlider(value, minValue, maxValue, step, path, integerValue);
        },
        .makeStepper = [&factory](const StepperSetting& setting, const std::vector<std::string>& path)
            -> std::unique_ptr<Node> { return factory.makeStepper(setting, path); },
        .makeText = [&factory](
                        const std::string& value, const std::string& placeholder, const std::vector<std::string>& path
                    ) -> std::unique_ptr<Node> { return factory.makeText(value, placeholder, path); },
        .makeColorSpecPicker = [&factory](const ColorSpecPickerSetting& setting, const std::vector<std::string>& path)
            -> std::unique_ptr<Node> { return factory.makeColorSpecPicker(setting, path); },
        .makeListBlock = [&factory](
                             Flex& section, const SettingEntry& entry, const ListSetting& list
                         ) { factory.makeListBlock(section, entry, list); },
        .makeStringMapBlock = [&factory](
                                  Flex& section, const SettingEntry& entry, const StringMapSetting& map
                              ) { factory.makeStringMapBlock(section, entry, map); },
        .supportsTaskbarWorkspaceGrouping = ctx.supportsTaskbarWorkspaceGrouping,
    };
  }

  std::size_t
  addSettingsContentSections(Flex& content, const std::vector<SettingEntry>& registry, SettingsContentContext ctx) {
    const float scale = ctx.scale;
    if (!ctx.searchQuery.empty()) {
      return addSettingsSearchResults(content, registry, ctx);
    }

    const auto groupLabel = [](std::string_view group) -> std::string {
      return i18n::tr("settings.navigation.groups." + std::string(group));
    };

    SettingsControlFactory factory(ctx);

    const auto makeRow = [&](Flex& section, const SettingEntry& entry, std::unique_ptr<Node> control) {
      factory.makeRow(section, entry, std::move(control));
    };

    const auto makeToggle = [&](bool checked, bool enabled, const std::vector<std::string>& path,
                                std::optional<bool> clearWhenValue = std::nullopt) {
      return factory.makeToggle(checked, enabled, path, clearWhenValue);
    };

    const auto makeSelect = [&](const SelectSetting& setting,
                                const std::vector<std::string>& path) -> std::unique_ptr<Node> {
      return factory.makeSelect(setting, path);
    };

    const auto makeText = [&](const std::string& value, const std::string& placeholder,
                              const std::vector<std::string>& path, float width = 0.0F,
                              const std::string& emptyValue = {}) {
      return factory.makeText(value, placeholder, path, width, emptyValue);
    };

    const auto makeTextWithPathBrowse = [&](const TextSetting& setting, const std::vector<std::string>& path) {
      return factory.makePathBrowse(setting, path);
    };

    const auto makeGlyphText = [&](const TextSetting& setting,
                                   const std::vector<std::string>& path) -> std::unique_ptr<Node> {
      auto wrap = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * scale});
      wrap->addChild(makeText(setting.value, setting.placeholder, path, setting.width));

      auto pickerButton = ui::button({
          .glyph = "apps",
          .glyphSize = Style::fontSizeBody * scale,
          .variant = ButtonVariant::Default,
          .minWidth = Style::controlHeight * scale,
          .minHeight = Style::controlHeight * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = [setOverride = ctx.setOverride, path, currentValue = setting.value] {
            GlyphPickerDialogOptions options;
            if (!currentValue.empty()) {
              options.initialGlyph = currentValue;
            }
            (void)GlyphPickerDialog::open(
                std::move(options), [setOverride, path](std::optional<GlyphPickerResult> result) {
                  if (!result.has_value()) {
                    return;
                  }
                  setOverride(path, result->name);
                }
            );
          },
      });
      wrap->addChild(std::move(pickerButton));
      return wrap;
    };

    const auto makeStepper = [&](const StepperSetting& setting, const std::vector<std::string>& path) {
      return factory.makeStepper(setting, path);
    };

    const auto makeOptionalStepper = [&](const OptionalStepperSetting& setting, const std::vector<std::string>& path) {
      return factory.makeOptionalStepper(setting, path);
    };

    const auto makeColorSpecPicker = [&](const ColorSpecPickerSetting& setting,
                                         const std::vector<std::string>& path) -> std::unique_ptr<Node> {
      return factory.makeColorSpecPicker(setting, path);
    };

    const auto makeSearchPickerButton = [&](const SettingEntry& entry,
                                            const SearchPickerSetting& setting) -> std::unique_ptr<Node> {
      return factory.makeSearchPicker(setting, entry.title, entry.path);
    };

    const auto makeCollectionBlock = [&](const SettingEntry& entry, bool overridden) {
      return factory.makeCollectionBlock(entry, overridden);
    };

    const auto makeMultiSelectBlock = [&](Flex& section, const SettingEntry& entry, const MultiSelectSetting& setting) {
      const bool overridden = ctx.configService != nullptr
          && settingEntryHasEffectiveOverride(entry, *ctx.configService, ctx.compositorSettings);

      auto block = makeCollectionBlock(entry, overridden);

      auto checkRow = ui::row(
          {.align = FlexAlign::Center,
           .wrap = true,
           .gap = Style::spaceMd * scale,
           .paddingV = Style::spaceXs * scale,
           .paddingH = 0.0F,
           .fillWidth = true}
      );

      auto options = setting.options;
      auto selected = setting.selectedValues;
      const bool requireAtLeastOne = setting.requireAtLeastOne;
      const bool persistUnselected = setting.persistUnselected;
      auto path = entry.path;

      for (const auto& option : options) {
        auto item = ui::row({.align = FlexAlign::Center, .gap = Style::spaceXs * scale});

        const bool isSelected = std::ranges::contains(selected, option.value);
        const std::string optionValue = option.value;
        auto checkbox = ui::checkbox({
            .checked = isSelected,
            .scale = scale,
            .onChange = [setOverride = ctx.setOverride, requestRebuild = ctx.requestRebuild, path, options, selected,
                         optionValue, requireAtLeastOne, persistUnselected](bool checked) mutable {
              auto it = std::ranges::find(selected, optionValue);
              if (checked) {
                if (it == selected.end()) {
                  selected.push_back(optionValue);
                }
              } else {
                if (it != selected.end()) {
                  if (requireAtLeastOne && selected.size() <= 1) {
                    requestRebuild();
                    return;
                  }
                  selected.erase(it);
                }
              }
              // Preserve the option order so the override file is stable. When
              // persistUnselected is set, store the unchecked complement (denylist).
              std::vector<std::string> ordered;
              ordered.reserve(options.size());
              for (const auto& opt : options) {
                if (std::ranges::contains(selected, opt.value) != persistUnselected) {
                  ordered.push_back(opt.value);
                }
              }
              setOverride(path, ordered);
            },
            .configure = [&](Checkbox& box) {
              box.focusArea()->setTabFocusKey(StringUtils::join(path, ".") + "=" + optionValue);
            },
        });
        item->addChild(std::move(checkbox));
        item->addChild(makeLabel(
            option.label, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Label1), FontWeight::Normal
        ));

        checkRow->addChild(std::move(item));
      }

      block->addChild(std::move(checkRow));
      section.addChild(std::move(block));
    };

    const auto makeListBlock = [&](Flex& section, const SettingEntry& entry, const ListSetting& list) {
      factory.makeListBlock(section, entry, list);
    };

    const auto makePinnedAppsBlock = [&](Flex& card, const SettingEntry& entry, const ListSetting& pinned) {
      auto state = std::make_shared<std::vector<std::string>>(pinned.items);
      const auto commit = [setOverride = ctx.setOverride, path = entry.path, state, req = ctx.requestContentRebuild] {
        setOverride(path, *state);
        req();
      };

      auto list = std::make_unique<ReorderList>(scale, [state, commit](ReorderDrag::Move move) {
        if (applyReorder(*state, move)) {
          commit();
        }
      });
      list->setAlign(FlexAlign::Stretch);
      std::vector<Node*> rows;
      // The launcher's own lookup: an app that is not installed keeps its id as its name.
      const std::vector<DesktopEntry> apps = shell::dock::pinned_apps::resolveEntries(*state);
      for (std::size_t idx = 0; idx < apps.size(); ++idx) {
        auto row = page_rows::row(scale);
        row->setGap(Style::spaceMd * scale);
        if (apps.size() > 1) {
          row->addChild(list->reorder().makeHandle(idx, i18n::tr("settings.controls.list.drag")));
        }
        std::unique_ptr<Node> icon = ctx.appIcon ? ctx.appIcon(apps[idx], Tokens::sizeSymbol * scale) : nullptr;
        if (icon == nullptr) {
          icon = page_rows::symbol("apps", Tokens::sizeSymbol * scale, ColorRole::Label2);
        }
        row->addChild(std::move(icon));
        row->addChild(page_rows::title(apps[idx].name, scale));
        row->addChild(page_rows::iconButton(
            "trash", i18n::tr("settings.app-picker.remove"), scale, [state, commit, idx] {
              state->erase(state->begin() + static_cast<std::ptrdiff_t>(idx));
              commit();
            }
        ));
        rows.push_back(list->addChild(std::move(row)));
      }
      if (!rows.empty()) {
        addSettingsRowSeparators(*list, scale);
        std::vector<Node*> separators;
        for (const auto& child : list->children()) {
          if (std::ranges::find(rows, child.get()) == rows.end()) {
            separators.push_back(child.get());
          }
        }
        list->reorder().attach(*list, std::move(rows), std::move(separators));
        card.addChild(std::move(list));
      }

      Flex* addRow = page_rows::addActionRow(
          card, i18n::tr("settings.app-picker.add"), !state->empty(), scale,
          [open = ctx.openSearchPickerPopup, state, commit] {
            open(appPickerRequest(*desktopEntriesSnapshot(), *state, [state, commit](const std::string& id) {
              state->push_back(id);
              commit();
            }));
          }
      );
      if (ctx.configService != nullptr && ctx.configService->hasEffectiveOverride(entry.path)) {
        addRow->addChild(factory.makeResetButton(entry.path));
      }
    };

    const auto makeSessionActionsInlineBlock = [&](Flex& card, const SettingEntry& entry,
                                                   const SessionPanelActionsSetting& sa) {
      const bool overridden = ctx.configService != nullptr
          && settingEntryHasEffectiveOverride(entry, *ctx.configService, ctx.compositorSettings);

      const std::vector<SelectOption> kindOptions = settings::sessionActionKindOptions();

      auto state = std::make_shared<std::vector<SessionPanelActionConfig>>(sa.items);
      if (ctx.bindSessionActionsEditState) {
        ctx.bindSessionActionsEditState(state);
      }
      const auto commit = [setOverride = ctx.setOverride, path = entry.path, state, req = ctx.requestContentRebuild] {
        setOverride(path, *state);
        req();
      };

      auto list = std::make_unique<ReorderList>(scale, [state, commit](ReorderDrag::Move move) {
        if (applyReorder(*state, move)) {
          commit();
        }
      });
      list->setAlign(FlexAlign::Stretch);
      std::vector<Node*> rows;

      for (std::size_t idx = 0; idx < state->size(); ++idx) {
        auto row = page_rows::row(scale);
        row->setGap(Style::spaceMd * scale);

        if (state->size() > 1) {
          row->addChild(list->reorder().makeHandle(idx, i18n::tr("settings.controls.list.drag")));
        }

        Label* summaryLabel = nullptr;
        auto summary = ui::label({
            .out = &summaryLabel,
            .text = sessionActionRowSummary(kindOptions, (*state)[idx]),
            .fontSize = Style::fontSizeBody * scale,
            .color = colorSpecFromRole(ColorRole::Label1),
            .flexGrow = 1.0F,
        });
        if (ctx.registerSessionActionSummaryLabel) {
          ctx.registerSessionActionSummaryLabel(idx, summaryLabel);
        }
        row->addChild(std::move(summary));

        auto enabledToggle = ui::toggle({
            .checked = (*state)[idx].enabled,
            .scale = scale,
            .onChange =
                [state, rowIndex = idx, commit](bool v) {
                  (*state)[rowIndex].enabled = v;
                  commit();
                },
            .configure = [idx](
                             Toggle& toggle
                         ) { toggle.setTabFocusKey("settings.session-actions." + std::to_string(idx) + ".enabled"); },
        });
        row->addChild(std::move(enabledToggle));
        row->addChild(page_rows::chevronButton(
            sessionActionRowSummary(kindOptions, (*state)[idx]), scale,
            [openEntry = ctx.openSessionActionEntryEditor, idx] {
              if (openEntry) {
                openEntry(idx);
              }
            }
        ));

        rows.push_back(list->addChild(std::move(row)));
      }
      if (!rows.empty()) {
        addSettingsRowSeparators(*list, scale);
        std::vector<Node*> separators;
        for (const auto& child : list->children()) {
          if (std::ranges::find(rows, child.get()) == rows.end()) {
            separators.push_back(child.get());
          }
        }
        list->reorder().attach(*list, std::move(rows), std::move(separators));
        card.addChild(std::move(list));
      }

      Flex* addRow = page_rows::addActionRow(
          card, i18n::tr("settings.session-actions.add"), false, scale,
          [state, commit, openEntry = ctx.openSessionActionEntryEditor] {
            state->push_back(SessionPanelActionConfig{.action = "command"});
            commit();
            if (openEntry) {
              openEntry(state->size() - 1);
            }
          }
      );
      if (overridden) {
        addRow->addChild(factory.makeResetButton(entry.path));
      }
    };

    const auto makeNotificationFiltersInlineBlock = [&](Flex& card, const SettingEntry& entry,
                                                        const NotificationFiltersSetting& filters) {
      const bool overridden = ctx.configService != nullptr
          && settingEntryHasEffectiveOverride(entry, *ctx.configService, ctx.compositorSettings);

      auto state = std::make_shared<std::vector<NotificationFilterConfig>>(filters.items);
      normalizeNotificationFilterNames(*state);
      const auto commit = [setOverride = ctx.setOverride, path = entry.path, state, req = ctx.requestContentRebuild] {
        normalizeNotificationFilterNames(*state);
        setOverride(path, *state);
        req();
      };

      const auto apps = desktopEntriesSnapshot();
      std::vector<std::string> listed;
      for (std::size_t idx = 0; idx < state->size(); ++idx) {
        const NotificationFilterConfig& rule = (*state)[idx];
        const DesktopEntry* app = notification_apps::appOf(*apps, rule);
        const std::string name = notification_apps::title(*apps, rule);
        std::unique_ptr<Node> icon;
        if (app != nullptr) {
          listed.push_back(app->id);
          if (ctx.appIcon) {
            icon = ctx.appIcon(*app, Tokens::sizeSymbol * scale);
          }
        }
        if (icon == nullptr) {
          icon = page_rows::symbol("notifications", Tokens::sizeSymbol * scale, ColorRole::Label2);
        }
        auto row = page_rows::row(scale);
        row->setGap(Style::spaceMd * scale);
        row->addChild(std::move(icon));
        row->addChild(page_rows::title(name, scale));

        auto enabledToggle = ui::toggle({
            .checked = (*state)[idx].enabled,
            .scale = scale,
            .onChange =
                [state, rowIndex = idx, commit](bool v) {
                  (*state)[rowIndex].enabled = v;
                  commit();
                },
            .configure =
                [idx](Toggle& toggle) {
                  toggle.setTabFocusKey("settings.notifications.filter." + std::to_string(idx) + ".enabled");
                },
        });
        row->addChild(std::move(enabledToggle));
        row->addChild(page_rows::chevronButton(
            name, scale, [openEntry = ctx.openNotificationFilterEntryEditor, idx] {
              if (openEntry) {
                openEntry(idx);
              }
            }
        ));
        card.addChild(std::move(row));
      }

      const auto add = [state, commit](const std::string& id) {
        const auto entries = desktopEntriesSnapshot();
        if (const auto app = std::ranges::find(*entries, id, &DesktopEntry::id); app != entries->end()) {
          state->push_back(notification_apps::ruleFor(*app));
          commit();
        }
      };
      Flex* addRow = page_rows::addActionRow(
          card, i18n::tr("settings.app-picker.add"), !state->empty(), scale,
          [open = ctx.openSearchPickerPopup, listed, add] {
            open(appPickerRequest(*desktopEntriesSnapshot(), listed, add));
          }
      );
      if (overridden) {
        addRow->addChild(factory.makeResetButton(entry.path));
      }
    };

    const auto makeControl = [&](const SettingEntry& entry) -> std::unique_ptr<Node> {
      return std::visit(
          [&](const auto& control) -> std::unique_ptr<Node> {
            using T = std::decay_t<decltype(control)>;
            if constexpr (std::is_same_v<T, ToggleSetting>) {
              if (control.onChange) {
                return ui::toggle({
                    .checked = control.checked,
                    .enabled = control.enabled,
                    .scale = scale,
                    .onChange = [onChange = control.onChange, rebuild = ctx.requestRebuild](bool value) {
                      onChange(value, rebuild);
                    },
                });
              }
              if (control.groupedCommit) {
                return ui::toggle({
                    .checked = control.checked,
                    .enabled = control.enabled,
                    .scale = scale,
                    .onChange = [commit = control.groupedCommit, setOverrides = ctx.setOverrides](bool value) {
                      setOverrides(commit(value));
                    },
                });
              }
              if (!control.valuePath.empty()) {
                return factory.makeValueToggle(control.checked, control.valuePath, control.onValue, control.offValue);
              }
              return makeToggle(control.checked, control.enabled, entry.path);
            } else if constexpr (std::is_same_v<T, SelectSetting>) {
              return makeSelect(control, entry.path);
            } else if constexpr (std::is_same_v<T, SliderSetting>) {
              return factory.makeSlider(
                  control.value, control.minValue, control.maxValue, control.step, entry.path, control.integerValue,
                  control.linkedCommit, control.valueSuffix, control.invertSlot, control.invertEnabled,
                  control.showValue, control.stepRatio
              );
            } else if constexpr (std::is_same_v<T, TextSetting>) {
              if (isDockLauncherIconPath(entry.path)) {
                return makeGlyphText(control, entry.path);
              }
              if (control.browseMode != TextSettingBrowseMode::None) {
                return makeTextWithPathBrowse(control, entry.path);
              }
              return makeText(control.value, control.placeholder, entry.path, control.width, control.emptyValue);
            } else if constexpr (std::is_same_v<T, OptionalStepperSetting>) {
              return makeOptionalStepper(control, entry.path);
            } else if constexpr (std::is_same_v<T, StepperSetting>) {
              return makeStepper(control, entry.path);
            } else if constexpr (std::is_same_v<T, SearchPickerSetting>) {
              return nullptr;
            } else if constexpr (std::is_same_v<T, MultiSelectSetting>) {
              return nullptr;
            } else if constexpr (std::is_same_v<T, ListSetting>) {
              return nullptr;
            } else if constexpr (std::is_same_v<T, StringMapSetting>) {
              return nullptr;
            } else if constexpr (std::is_same_v<T, SessionPanelActionsSetting>) {
              return nullptr;
            } else if constexpr (std::is_same_v<T, NotificationFiltersSetting>) {
              return nullptr;
            } else if constexpr (std::is_same_v<T, PageLinkSetting>) {
              return nullptr;
            } else if constexpr (std::is_same_v<T, ButtonSetting>) {
              const auto button = [&]() -> std::unique_ptr<Button> {
                if (control.glyph.empty()) {
                  return ui::button({
                      .text = control.label,
                      .fontSize = Style::fontSizeBody * scale,
                      .variant = control.variant,
                      .minHeight = Style::controlHeight * scale,
                      .paddingV = Style::spaceSm * scale,
                      .paddingH = Style::spaceMd * scale,
                      .radius = Style::scaledRadiusMd(scale),
                      .onClick = control.action,
                  });
                }
                return ui::button({
                    .text = control.label,
                    .glyph = control.glyph,
                    .fontSize = Style::fontSizeBody * scale,
                    .glyphSize = Style::fontSizeBody * scale,
                    .variant = control.variant,
                    .minHeight = Style::controlHeight * scale,
                    .paddingV = Style::spaceSm * scale,
                    .paddingH = Style::spaceMd * scale,
                    .radius = Style::scaledRadiusMd(scale),
                    .onClick = control.action,
                });
              };
              if (control.value.empty()) {
                return button();
              }
              auto value = makeLabel(
                  control.value, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Label2), FontWeight::Normal
              );
              if (control.label.empty()) {
                return value;
              }
              return ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * scale}, std::move(value), button());
            } else if constexpr (std::is_same_v<T, KeysSetting>) {
              return makeChordButton(control.shown, false, ColorRole::Label2, scale, control.open);
            } else if constexpr (std::is_same_v<T, ColorSpecPickerSetting>) {
              return makeColorSpecPicker(control, entry.path);
            } else if constexpr (std::is_same_v<T, GestureActionSetting>) {
              return factory.makeGestureActionRow(control, entry.title, entry.path);
            }
          },
          entry.control
      );
    };

    std::vector<SettingsSection> shownSections;
    std::string activeGroupKey;
    Flex* activeGroupBody = nullptr;
    bool sectionTargeted = false;
    std::size_t visibleEntries = 0;
    std::vector<Flex*> cardBodies;

    BarWidgetEditorContext barWidgetEditorCtx = makeBarWidgetEditorContext(factory);

    const auto isEntryVisible = [&](const SettingEntry& e) -> bool {
      return !e.visibleWhen || e.visibleWhen(ctx.config);
    };

    const std::string_view selectedBarName =
        ctx.selectedBar != nullptr ? std::string_view{ctx.selectedBar->name} : std::string_view{};
    const std::string_view selectedMonitorMatch = ctx.selectedMonitorOverride;

    const auto entryOnOpenPage = [&](const SettingEntry& entry) -> bool {
      return entry.detail == ctx.detail
          && settingEntryOnPage(entry, ctx.selectedSection, selectedBarName, selectedMonitorMatch)
          && isEntryVisible(entry) && !settingEntryDrawnByPage(entry);
    };
    const auto* openPage = settingsPageFromId(ctx.selectedSection);
    // A card stands where its first listed row does and joins its rows from every section of the page.
    std::unordered_map<std::string_view, std::size_t> cardPlace;
    for (const auto& entry : registry) {
      if (const std::size_t place = settingRowPlace(entry); place != kUnplacedRow && entryOnOpenPage(entry)) {
        const auto [it, added] = cardPlace.try_emplace(entry.group, place);
        it->second = std::min(it->second, place);
      }
    }
    const auto listedOf = [&](const SettingEntry& entry) {
      return openPage == nullptr ? std::nullopt : settingListedRow(entry, openPage->id);
    };
    const auto groupKeyOf = [&](const SettingEntry& entry) -> std::string {
      if (const auto listed = listedOf(entry)) {
        return std::string(listed->group);
      }
      return cardPlace.contains(entry.group) ? entry.group : barSettingContentSectionKey(entry) + '\x1F' + entry.group;
    };
    // Coalesce entries by card so each one renders once even if its entries were declared non-contiguously in the
    // registry. See coalesceByGroupKey(). Cards without a listed row follow in the page's section order.
    auto entryOrder = coalesceByGroupKey(registry.size(), [&](std::size_t i) { return groupKeyOf(registry[i]); });
    std::ranges::stable_sort(entryOrder, {}, [&](std::size_t i) {
      const auto& entry = registry[i];
      if (const auto listed = listedOf(entry)) {
        return std::pair{std::size_t{0}, listed->place};
      }
      if (const auto card = cardPlace.find(entry.group); card != cardPlace.end()) {
        return std::pair{card->second, settingRowPlace(entry)};
      }
      const std::size_t section = openPage == nullptr
          ? 0
          : static_cast<std::size_t>(std::ranges::find(openPage->sections, entry.section) - openPage->sections.begin());
      return std::pair{kUnplacedRow, section};
    });
    const auto groupCaption = [&](const SettingEntry& entry) {
      if (const auto listed = listedOf(entry)) {
        return groupLabel(listed->group);
      }
      return entry.group.empty() || entry.group.front() == '~' ? std::string{} : groupLabel(entry.group);
    };

    if (selectedPageShows(ctx.selectedSection, "dock")) {
      content.addChild(makeDockPreview(ctx.config.dock, scale));
    }

    for (const std::size_t entryIndex : entryOrder) {
      const auto& entry = registry[entryIndex];
      if (!entryOnOpenPage(entry)) {
        continue;
      }

      // The bar's lanes are cards of their own under one heading, not rows of a card.
      if (isBarWidgetListPath(entry.path)) {
        if (isFirstBarWidgetListPath(entry.path)) {
          Flex* lanes = addBarWidgetLaneEditor(content, entry, barWidgetEditorCtx);
          activeGroupBody = nullptr;
          if (!ctx.highlightKey.empty() && ctx.highlightKey.starts_with("bar.") && ctx.setScrollTarget) {
            const std::string_view lane = ctx.highlightKey.substr(ctx.highlightKey.rfind('.') + 1);
            if (lane == "start" || lane == "center" || lane == "end") {
              ctx.setScrollTarget(lanes);
            }
          }
        }
        ++visibleEntries;
        continue;
      }

      if (!std::ranges::contains(shownSections, entry.section)) {
        shownSections.push_back(entry.section);
        if (ctx.config.shell.offlineMode && settingsSectionNeedsOfflineModeNotice(entry.section)) {
          const bool showDisableHint = entry.section != SettingsSection::Security;
          content.addChild(makeOfflineModeNotice(scale, offlineModeNoticeMessage(entry.section), showDisableHint));
        }
      }
      if (activeGroupBody == nullptr || groupKeyOf(entry) != activeGroupKey) {
        activeGroupKey = groupKeyOf(entry);
        activeGroupBody = addSettingsGroupCard(content, groupCaption(entry), scale);
        cardBodies.push_back(activeGroupBody);
        if (!sectionTargeted && !ctx.scrollSection.empty() && ctx.scrollSection == settingsSectionId(entry.section)
            && ctx.setScrollTarget) {
          sectionTargeted = true;
          ctx.setScrollTarget(content.children().back().get());
        }
        if (entry.section == SettingsSection::Power && entry.group == "~idle-lock") {
          if (const auto custom = idle_times::customRuleCount(ctx.config.idle.behaviors); custom > 0) {
            page_rows::addFootnote(
                *activeGroupBody, i18n::trp("settings.idle.custom-rules", static_cast<long>(custom)), scale
            );
          }
        }
        if (entry.section == SettingsSection::Screenshot && entry.group == "screenshot-output") {
          page_rows::addFootnote(*activeGroupBody, i18n::tr("settings.schema.shell.screenshot-output.description"), scale);
        }
        const auto footnote = [&](std::string_view key) {
          page_rows::addFootnote(*activeGroupBody, i18n::tr("settings.accessibility." + std::string(key)), scale);
        };
        if (entry.section == SettingsSection::KeyboardHelp && entry.group == "typing") {
          const bool gesture = ctx.compositorSettings != nullptr
              && ctx.compositorSettings->value("input.accessibility.accessibility_shortcuts") == "true";
          footnote(gesture ? "sticky-shortcut-footnote" : "sticky-footnote");
        } else if (entry.section == SettingsSection::KeyboardHelp && entry.group == "pointer-keys") {
          footnote("mouse-footnote");
        } else if (entry.section == SettingsSection::KeyboardHelp && entry.group == "~shortcuts") {
          footnote("shortcuts-footnote");
        } else if (entry.section == SettingsSection::TextInPictures && entry.group == "picture-text-scripts") {
          page_rows::addFootnote(*activeGroupBody, i18n::tr("settings.picture-text.footnote"), scale);
        } else if (listedOf(entry) && !entry.path.empty() && entry.path.back() == "screen_reader") {
          // The list shows no row descriptions: why the switch is off limits, or its shortcut, goes under the card.
          page_rows::addFootnote(*activeGroupBody, entry.subtitle, scale);
        } else if (entry.section == SettingsSection::HoverClick && entry.group == "~hover-click") {
          footnote("hover-footnote");
        } else if (entry.section == SettingsSection::Zoom && entry.group == "zoom" && ctx.compositorSettings != nullptr) {
          if (const std::string text = zoomFootnote(*ctx.compositorSettings); !text.empty()) {
            page_rows::addFootnote(*activeGroupBody, text, scale);
          }
        } else if (const std::string text = speechFootnote(entry, ctx.compositorSettings); !text.empty()) {
          page_rows::addFootnote(*activeGroupBody, text, scale);
        }
      }
      const std::size_t childrenBefore = activeGroupBody->children().size();
      if (const auto* list = std::get_if<ListSetting>(&entry.control)) {
        if (entry.path == std::vector<std::string>{"shell", "launcher", "pinned"}) {
          makePinnedAppsBlock(*activeGroupBody, entry, *list);
        } else {
          makeListBlock(*activeGroupBody, entry, *list);
        }
      } else if (const auto* map = std::get_if<StringMapSetting>(&entry.control)) {
        factory.makeStringMapBlock(*activeGroupBody, entry, *map);
      } else if (const auto* sessionActs = std::get_if<SessionPanelActionsSetting>(&entry.control)) {
        makeSessionActionsInlineBlock(*activeGroupBody, entry, *sessionActs);
      } else if (const auto* filters = std::get_if<NotificationFiltersSetting>(&entry.control)) {
        makeNotificationFiltersInlineBlock(*activeGroupBody, entry, *filters);
      } else if (const auto* tiles = std::get_if<SelectSetting>(&entry.control);
                 tiles != nullptr && tiles->tiles
                 && (entry.path.back() == "mode" || entry.path.back() == "desktop_layout")) {
        activeGroupBody->addChild(ui::column(
            {.align = FlexAlign::Stretch, .paddingV = Style::spaceSm * scale},
            factory.makeSelect(*tiles, entry.path)
        ));
      } else if (const auto* picker = std::get_if<SearchPickerSetting>(&entry.control)) {
        makeRow(*activeGroupBody, entry, makeSearchPickerButton(entry, *picker));
      } else if (const auto* multi = std::get_if<MultiSelectSetting>(&entry.control)) {
        makeMultiSelectBlock(*activeGroupBody, entry, *multi);
      } else if (const auto* link = std::get_if<PageLinkSetting>(&entry.control)) {
        const auto listed = listedOf(entry);
        page_rows::addInfoRow(
            *activeGroupBody, listed ? listed->glyph : std::string_view{}, entry.title, link->value, scale, link->open
        );
      } else if (const auto listed = listedOf(entry)) {
        SettingEntry uncaptioned = entry;
        uncaptioned.subtitle.clear();
        makeRow(*activeGroupBody, uncaptioned, makeControl(entry));
        auto* row = static_cast<Flex*>(activeGroupBody->children().back().get());
        row->setGap(Style::spaceMd * scale);
        row->insertChildAt(0, page_rows::symbol(listed->glyph, Tokens::sizeSymbol * scale, ColorRole::Label2));
      } else {
        makeRow(*activeGroupBody, entry, makeControl(entry));
      }
      if (!ctx.highlightKey.empty() && ctx.highlightKey == settingEntryKey(entry)) {
        const auto& body = activeGroupBody->children();
        const bool grew = body.size() > childrenBefore;
        if (auto* target = dynamic_cast<Flex*>(grew ? body[childrenBefore].get() : body.empty() ? nullptr : body.back().get())) {
          target->setFill(selectionStyle().highlightFill);
          target->setRadius(Style::scaledRadiusMd(scale));
          if (ctx.setScrollTarget) {
            ctx.setScrollTarget(target);
          }
          if (ctx.fadeHighlight) {
            ctx.fadeHighlight(*target);
          }
        }
      }
      ++visibleEntries;
    }

    for (Flex* body : cardBodies) {
      addSettingsRowSeparators(*body, scale);
    }

    // Pages with custom content (addSettingsPlugins and the window's add*Content) fill the rest of the page.
    const bool customPage = std::ranges::any_of(
        std::array{"plugins", "displays", "input", "shortcuts", "date-time", "language", "default-apps", "devices",
                   "hooks", "services"},
        [&](std::string_view sectionId) { return selectedPageShows(ctx.selectedSection, sectionId); }
    ) || settingsPageHasOwnContent(ctx.selectedSection);
    const bool placeholderPage = openPage != nullptr && openPage->sections.empty();
    if (visibleEntries == 0 && !customPage) {
      // Empty state (rulebook 9.13): symbol 48 label_3, title-3, one footnote line; no card.
      auto emptyState = ui::column({
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .gap = Style::spaceSm * scale,
          .padding = Tokens::spaceP48 * scale,
          .fillWidth = true,
      });
      emptyState->addChild(ui::glyph({
          .glyph = std::string(
              placeholderPage && !openPage->glyph.empty() ? openPage->glyph : "search"
          ),
          .glyphSize = 48.0F * scale,
          .color = colorSpecFromRole(ColorRole::Label3),
      }));
      emptyState->addChild(makeLabel(
          i18n::tr(
              placeholderPage ? "settings.pages.empty-title" : "settings.window.no-results"
          ),
          Tokens::typeTitle3.size * scale, colorSpecFromRole(ColorRole::Label1), FontWeight::SemiBold
      ));
      emptyState->addChild(makeLabel(
          i18n::tr(placeholderPage ? "settings.pages.empty-hint" : "settings.window.no-results-hint"),
          Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Label2), FontWeight::Normal
      ));
      content.addChild(std::move(emptyState));
    }

    return visibleEntries;
  }

} // namespace settings
