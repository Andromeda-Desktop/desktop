#include "config/config_types.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "session/session_settings.h"
#include "session/session_action_meta.h"
#include "shell/settings/keybind_recorder.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/reorder_controller.h"
#include "ui/controls/select.h"
#include "ui/controls/stepper.h"
#include "ui/controls/toggle.h"
#include "ui/dialogs/glyph_picker_dialog.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace settings {
  namespace {

    std::vector<SelectOption> sessionActionVariantOptions() {
      std::vector<SelectOption> options;
      for (const auto& variant : kSessionActionButtonVariants) {
        options.push_back(SelectOption{std::string(variant.key), i18n::tr(variant.labelKey), {}});
      }
      return options;
    }

  } // namespace

  void addSessionActionRows(Flex& card, SettingsControlFactory& factory, const SettingEntry& entry) {
    const SettingsContentContext& ctx = factory.context();
    const float scale = ctx.scale;
    const std::vector<SelectOption> kinds = sessionActionKindOptions();
    auto state = std::make_shared<std::vector<SessionAction>>(
        std::get<SessionPanelActionsSetting>(entry.control).items
    );
    if (ctx.bindSessionActionsEditState) {
      ctx.bindSessionActionsEditState(state);
    }
    const auto commit = [setOverride = ctx.setOverride, path = entry.path, state, rebuild = ctx.requestContentRebuild] {
      setOverride(path, overrideRows(*state));
      rebuild();
    };

    auto list = std::make_unique<ReorderList>(scale, [state, commit](ReorderDrag::Move move) {
      if (applyReorder(*state, move)) {
        commit();
      }
    });
    list->setAlign(FlexAlign::Stretch);
    std::vector<Node*> rows;
    for (std::size_t index = 0; index < state->size(); ++index) {
      auto row = page_rows::row(scale);
      row->setGap(Tokens::spaceP4 * scale);
      if (state->size() > 1) {
        auto handle = list->reorder().makeHandle(index, i18n::tr("settings.controls.list.drag"));
        handle->setGlyphColor(colorSpecFromRole(ColorRole::Label3));
        row->addChild(std::move(handle));
      }
      const std::string name = sessionActionRowSummary(kinds, (*state)[index]);
      Label* label = nullptr;
      row->addChild(
          ui::button({
              .contentAlign = ButtonContentAlign::Start,
              .variant = ButtonVariant::Ghost,
              .customPalette = rovingRowPalette(),
              .minHeight = Tokens::sizeControlS * scale,
              .paddingV = 0.0F,
              .paddingH = Tokens::spaceP4 * scale,
              .radius = Style::scaledRadiusSm(scale),
              .flexGrow = 1.0F,
              .onClick =
                  [open = ctx.openSessionActionEntryEditor, index] {
                    if (open) {
                      open(index);
                    }
                  },
              .configure =
                  [&](Button& button) {
                    button.setAccessible({.role = AccessibleRole::Button, .name = name, .actionName = "press"});
                    button.addChild(
                        ui::label({
                            .out = &label,
                            .text = name,
                            .fontSize = Style::fontSizeBody * scale,
                            .color = colorSpecFromRole(ColorRole::Label1),
                            .maxLines = 1,
                            .ellipsize = TextEllipsize::End,
                            .flexGrow = 1.0F,
                        })
                    );
                  },
          })
      );
      if (ctx.registerSessionActionSummaryLabel) {
        ctx.registerSessionActionSummaryLabel(index, label);
      }
      row->addChild(
          ui::toggle({
              .checked = (*state)[index].enabled,
              .scale = scale,
              .onChange =
                  [state, index, commit](bool on) {
                    (*state)[index].enabled = on;
                    commit();
                  },
              .configure =
                  [index, &name](Toggle& toggle) {
                    toggle.accessibleState().name = name;
                    toggle.setTabFocusKey("settings.session-actions." + std::to_string(index) + ".enabled");
                  },
          })
      );
      rows.push_back(list->addChild(std::move(row)));
    }
    if (!rows.empty()) {
      list->reorder().attach(*list, std::move(rows), {});
      card.addChild(std::move(list));
    }

    Flex* add = page_rows::addActionRow(
        card, i18n::tr("settings.session-actions.add"), false, scale,
        [state, commit, open = ctx.openSessionActionEntryEditor] {
          state->push_back(SessionAction{.action = "command"});
          commit();
          if (open) {
            open(state->size() - 1);
          }
        }
    );
    add->setPadding(0.0F, Tokens::spaceP4 * scale);
    if (ctx.configService != nullptr
        && settingEntryHasEffectiveOverride(entry, *ctx.configService, ctx.compositorSettings)) {
      add->addChild(factory.makeResetButton(entry.path));
    }
  }

  void buildSessionActionEntryDetailContent(
      Flex& parent, SettingsContentContext& ctx, SessionAction& row, const std::function<void()>& persist
  ) {
    const float scale = ctx.scale;
    const float controlHeight = Style::controlHeight * scale;
    const std::vector<SelectOption> kindOptions = sessionActionKindOptions();

    // Every field is a caption label stacked over its control, with one gap inside
    // a field and a wider one between fields, so all labels and controls share the
    // same left edge and rhythm.
    const auto field = [scale](const std::string& label, std::unique_ptr<Node> control, float grow) {
      auto block = ui::column(
          {.align = FlexAlign::Stretch, .gap = Style::spaceXs * scale, .flexGrow = grow},
          makeLabel(
              std::move(label), Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Label2),
              FontWeight::Normal
          )
      );
      block->addChild(std::move(control));
      return block;
    };
    const auto pair = [scale](std::unique_ptr<Node> left, std::unique_ptr<Node> right) {
      auto line = ui::row({.align = FlexAlign::Start, .gap = Style::spaceMd * scale, .fillWidth = true});
      line->addChild(std::move(left));
      line->addChild(std::move(right));
      return line;
    };

    auto fields = ui::column({
        .align = FlexAlign::Stretch,
        .gap = Style::spaceMd * scale,
        .fillWidth = true,
    });

    // Glyph + behavior
    const auto previewGlyphForRow = [&row] {
      if (row.glyph.has_value() && !row.glyph->empty()) {
        return *row.glyph;
      }
      return std::string(session_action::defaultGlyph(row.action));
    };
    const auto hasCustomGlyph = [&row] { return row.glyph.has_value() && !row.glyph->empty(); };

    auto glyphBtnRow = ui::row({.align = FlexAlign::Center, .gap = Style::spaceXs * scale});

    Button* glyphPickBtnPtr = nullptr;
    auto glyphPickBtn = ui::button({
        .out = &glyphPickBtnPtr,
        .text = "",
        .glyph = previewGlyphForRow(),
        .glyphSize = Style::fontSizeBody * scale,
        .controlHeight = controlHeight,
        .variant = ButtonVariant::Default,
        .minWidth = controlHeight,
        .maxWidth = controlHeight,
        .padding = 0.0F,
        .radius = Style::scaledRadiusMd(scale),
    });

    Button* clearGlyphBtnPtr = nullptr;
    auto clearG = ui::button({
        .out = &clearGlyphBtnPtr,
        .text = i18n::tr("settings.session-actions.clear-glyph"),
        .fontSize = Style::fontSizeCaption * scale,
        .variant = ButtonVariant::Ghost,
        .minHeight = controlHeight,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusSm(scale),
        .visible = hasCustomGlyph(),
        .participatesInLayout = hasCustomGlyph(),
    });

    glyphPickBtn->setOnClick([&row, persist, glyphPickBtnPtr, clearGlyphBtnPtr] {
      GlyphPickerDialogOptions options;
      options.title = i18n::tr("settings.session-actions.glyph-picker-title");
      if (row.glyph.has_value() && !row.glyph->empty()) {
        options.initialGlyph = *row.glyph;
      }
      (void)GlyphPickerDialog::open(
          std::move(options),
          [&row, persist, glyphPickBtnPtr, clearGlyphBtnPtr](std::optional<GlyphPickerResult> result) {
            if (!result.has_value()) {
              return;
            }
            row.glyph = result->name;
            glyphPickBtnPtr->setGlyph(result->name);
            clearGlyphBtnPtr->setVisible(true);
            clearGlyphBtnPtr->setParticipatesInLayout(true);
            persist();
          }
      );
    });
    glyphBtnRow->addChild(std::move(glyphPickBtn));

    clearG->setOnClick([&row, persist, glyphPickBtnPtr, clearGlyphBtnPtr, previewGlyphForRow] {
      row.glyph = std::nullopt;
      glyphPickBtnPtr->setGlyph(previewGlyphForRow());
      clearGlyphBtnPtr->setVisible(false);
      clearGlyphBtnPtr->setParticipatesInLayout(false);
      persist();
    });
    glyphBtnRow->addChild(std::move(clearG));

    Input* cmdPtr = nullptr;
    const auto commandPlaceholder = [&row] {
      if (row.action == "command") {
        return i18n::tr("settings.session-actions.command-required-placeholder");
      }
      return i18n::tr("settings.session-actions.command-placeholder");
    };

    // Shell command
    auto cmdIn = ui::input({
        .out = &cmdPtr,
        .value = row.command.value_or(""),
        .placeholder = commandPlaceholder(),
        .fontSize = Style::fontSizeBody * scale,
        .controlHeight = controlHeight,
        .horizontalPadding = Style::spaceSm * scale,
        .minLayoutWidth = 280.0F * scale,
    });
    const auto commitCommand = [&row, persist, cmdPtr] {
      const std::string t = StringUtils::trim(cmdPtr->value());
      if (row.action == "command" && t.empty()) {
        row.command = std::nullopt;
        cmdPtr->setInvalid(true);
        return;
      }
      if (t.empty()) {
        row.command = std::nullopt;
      } else {
        row.command = t;
      }
      cmdPtr->setInvalid(false);
      persist();
    };
    cmdIn->setOnChange([cmdPtr](const std::string& /*t*/) { cmdPtr->setInvalid(false); });
    cmdIn->setOnSubmit([commitCommand](const std::string& /*text*/) { commitCommand(); });
    cmdIn->setOnFocusLoss(commitCommand);

    const auto selectedKindIndex = optionIndex(kindOptions, row.action);
    auto kindSelect = ui::select({
        .options = optionLabels(kindOptions),
        .selectedIndex = selectedKindIndex,
        .clearSelection = !selectedKindIndex.has_value(),
        .fontSize = Style::fontSizeBody * scale,
        .controlHeight = controlHeight,
        .glyphSize = Style::fontSizeBody * scale,
        .onSelectionChanged =
            [&row, kindOptions, persist, glyphPickBtnPtr, previewGlyphForRow, hasCustomGlyph, cmdPtr,
             commandPlaceholder](std::size_t index, std::string_view /*label*/) {
              if (index >= kindOptions.size()) {
                return;
              }
              const std::string& nextAction = kindOptions[index].value;
              if (nextAction == row.action) {
                return;
              }
              row.action = nextAction;
              if (cmdPtr != nullptr) {
                cmdPtr->setPlaceholder(commandPlaceholder());
                cmdPtr->setInvalid(false);
              }
              if (!hasCustomGlyph()) {
                glyphPickBtnPtr->setGlyph(previewGlyphForRow());
              }
              persist();
            },
        .configure = [](Select& select) { select.setFillWidth(true); },
    });

    fields->addChild(pair(
        field(i18n::tr("settings.session-actions.glyph-label"), std::move(glyphBtnRow), 0.0F),
        field(i18n::tr("settings.session-actions.kind-section-label"), std::move(kindSelect), 1.0F)
    ));

    // Label
    Input* labelPtr = nullptr;
    auto labelIn = ui::input({
        .out = &labelPtr,
        .value = row.label.value_or(""),
        .placeholder = i18n::tr("settings.session-actions.label-placeholder"),
        .fontSize = Style::fontSizeBody * scale,
        .controlHeight = controlHeight,
        .horizontalPadding = Style::spaceSm * scale,
        .minLayoutWidth = 200.0F * scale,
    });
    const auto commitLabel = [&row, persist, labelPtr] {
      const std::string t = StringUtils::trim(labelPtr->value());
      if (t.empty()) {
        row.label = std::nullopt;
      } else {
        row.label = t;
      }
      labelPtr->setInvalid(false);
      persist();
    };
    labelIn->setOnChange([labelPtr](const std::string& /*t*/) { labelPtr->setInvalid(false); });
    labelIn->setOnSubmit([commitLabel](const std::string& /*text*/) { commitLabel(); });
    labelIn->setOnFocusLoss(commitLabel);
    fields->addChild(field(i18n::tr("settings.session-actions.label-field"), std::move(labelIn), 0.0F));

    fields->addChild(field(i18n::tr("settings.session-actions.command-label"), std::move(cmdIn), 0.0F));

    // Button style + countdown
    const std::vector<SelectOption> variantOptions = sessionActionVariantOptions();
    const std::string selectedVariant(enumToKey(kSessionActionButtonVariants, row.variant));
    const auto selectedVariantIndex = optionIndex(variantOptions, selectedVariant);
    auto variantSelect = ui::select({
        .options = optionLabels(variantOptions),
        .selectedIndex = selectedVariantIndex,
        .clearSelection = !selectedVariantIndex.has_value(),
        .fontSize = Style::fontSizeBody * scale,
        .controlHeight = controlHeight,
        .glyphSize = Style::fontSizeBody * scale,
        .onSelectionChanged =
            [&row, variantOptions, persist](std::size_t index, std::string_view /*label*/) {
              if (index < variantOptions.size()) {
                if (auto parsed = enumFromKey(kSessionActionButtonVariants, variantOptions[index].value)) {
                  row.variant = *parsed;
                  persist();
                }
              }
            },
        .configure = [](Select& select) { select.setFillWidth(true); },
    });

    fields->addChild(field(i18n::tr("settings.session-actions.variant-label"), std::move(variantSelect), 0.0F));

    // Shortcuts: the clear button always holds its slot so both recorders keep the
    // same width whether or not a chord is set.
    const auto shortcutControl = [&row, persist, scale, controlHeight](
                                     std::optional<KeyChord> SessionAction::* member, ModifierPolicy policy
                                 ) {
      auto line = ui::row({.align = FlexAlign::Center, .gap = Style::spaceXs * scale, .fillWidth = true});

      KeybindRecorder* recorderPtr = nullptr;
      Button* clearBtnPtr = nullptr;
      auto recorder = ui::keybindRecorder({
          .out = &recorderPtr,
          .chord = row.*member,
          .scale = scale,
          .unsetPlaceholder = i18n::tr("settings.controls.keybind.unset-placeholder"),
          .recordingPlaceholder = i18n::tr("settings.controls.keybind.recording-placeholder"),
          .modifierPolicy = policy,
          .flexGrow = 1.0F,
          .configure = [controlHeight](KeybindRecorder& control) { control.setMinHeight(controlHeight); },
      });
      auto clearBtn = ui::button({
          .out = &clearBtnPtr,
          .glyph = "close",
          .name = i18n::tr("settings.app-picker.remove"),
          .glyphSize = Style::fontSizeCaption * scale,
          .variant = ButtonVariant::Ghost,
          .minWidth = controlHeight,
          .minHeight = controlHeight,
          .padding = Style::spaceXs * scale,
          .radius = Style::scaledRadiusSm(scale),
          .visible = (row.*member).has_value(),
      });
      recorderPtr->setOnCommit([&row, member, persist, clearBtnPtr](KeyChord chord) {
        row.*member = chord;
        clearBtnPtr->setVisible(true);
        persist();
      });
      clearBtnPtr->setOnClick([&row, member, persist, recorderPtr, clearBtnPtr] {
        row.*member = std::nullopt;
        recorderPtr->setChord(std::nullopt);
        clearBtnPtr->setVisible(false);
        persist();
      });
      line->addChild(std::move(recorder));
      line->addChild(std::move(clearBtn));
      return line;
    };

    fields->addChild(pair(
        field(
            i18n::tr("settings.session-actions.shortcut-label"),
            shortcutControl(&SessionAction::shortcut, ModifierPolicy::Optional), 1.0F
        ),
        // Required: bare or Shift+printable chords would be typed into the password field instead.
        field(
            i18n::tr("settings.session-actions.lockscreen-shortcut-label"),
            shortcutControl(&SessionAction::lockscreenShortcut, ModifierPolicy::Required), 1.0F
        )
    ));

    parent.addChild(std::move(fields));
  }

} // namespace settings
