#include "shell/settings/settings_bar_management.h"

#include "bar/bar_overrides.h"
#include "config/config_service.h"
#include "bar/bar_settings.h"
#include "config/config_types.h"
#include "dock/dock_settings.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace settings {
  namespace {

    std::unique_ptr<Label> makeLabel(
        std::string_view text, float fontSize, const ColorSpec& color, FontWeight fontWeight = FontWeight::Normal
    ) {
      return ui::label({
          .text = std::string(text),
          .fontSize = fontSize,
          .fontWeight = fontWeight,
          .color = color,
      });
    }

    // A new bar's name, beside its two buttons in half a page.
    constexpr float kNewNameWidth = 120.0F;

    std::unique_ptr<Button> makeManagementButton(
        std::string text, ButtonVariant variant, float scale, std::function<void()> onClick, std::string glyph = {},
        bool enabled = true
    ) {
      ui::ButtonProps props;
      props.text = std::move(text);
      if (!glyph.empty()) {
        props.glyph = std::move(glyph);
        props.glyphSize = Style::fontSizeCaption * scale;
      }
      props.fontSize = Style::fontSizeCaption * scale;
      props.enabled = enabled;
      props.variant = variant;
      props.minHeight = Style::controlHeight * scale;
      props.paddingV = Style::spaceXs * scale;
      props.paddingH = Style::spaceSm * scale;
      props.radius = Style::scaledRadiusSm(scale);
      props.onClick = std::move(onClick);
      return ui::button(std::move(props));
    }


    std::string normalizedConfigId(std::string_view text) { return StringUtils::trim(text); }

    bool isValidConfigId(std::string_view text) {
      const auto trimmed = StringUtils::trim(text);
      if (trimmed.empty()) {
        return false;
      }
      return std::ranges::all_of(trimmed, [](unsigned char c) { return std::isalnum(c) != 0 || c == '_' || c == '-'; });
    }

    bool barNameExists(const Config& cfg, std::string_view name) {
      return std::ranges::contains(bars(cfg), name, &BarConfig::name);
    }

    // One piece: the name of the bar or display, then what the caller adds.
    Flex* makeSection(Flex& content, const std::string& name, float scale) {
      auto actions = ui::row({.align = FlexAlign::Center, .gap = Style::spaceXs * scale});
      Flex* out = actions.get();
      content.addChild(pieces::line({}, name, std::move(actions), scale));
      return out;
    }

    struct Choice {
      std::string label;
      std::string key;
    };

    // One of a few names; more than fit side by side become a list.
    std::unique_ptr<Node> makePicker(
        const std::vector<Choice>& choices, std::string_view selected, float scale,
        std::function<void(std::string)> pick
    ) {
      constexpr std::size_t kSideBySide = 3;
      const auto chosen = std::ranges::find(choices, selected, &Choice::key);
      const std::size_t index = chosen == choices.end() ? 0 : static_cast<std::size_t>(chosen - choices.begin());
      std::vector<std::string> keys;
      for (const auto& choice : choices) {
        keys.push_back(choice.key);
      }
      auto onPick = [keys = std::move(keys), pick = std::move(pick)](std::size_t i) { pick(keys[i]); };
      if (choices.size() <= kSideBySide) {
        std::vector<ui::SegmentedOption> options;
        for (const auto& choice : choices) {
          options.push_back({.label = choice.label});
        }
        return ui::segmented(
            {.options = std::move(options), .selectedIndex = index, .scale = scale, .onChange = std::move(onPick)}
        );
      }
      std::vector<std::string> labels;
      for (const auto& choice : choices) {
        labels.push_back(choice.label);
      }
      return ui::select({
          .options = std::move(labels),
          .selectedIndex = index,
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .glyphSize = Style::fontSizeBody * scale,
          .width = metrics::kSelectWidth * scale,
          .height = Style::controlHeight * scale,
          .onSelectionChanged = [onPick = std::move(onPick)](std::size_t i, std::string_view) { onPick(i); },
      });
    }

    std::string nextAvailableBarName(const Config& cfg) {
      for (int i = 1;; ++i) {
        std::string candidate = i == 1 ? "bar" : std::format("bar_{}", i);
        if (!barNameExists(cfg, candidate)) {
          return candidate;
        }
      }
    }

    // Names and makes another bar.
    std::unique_ptr<Flex> makeNewBar(const SettingsBarManagementContext& ctx) {
      const float scale = ctx.scale;
      auto row = ui::row({.align = FlexAlign::Center, .gap = Style::spaceXs * scale});
      auto& creating = ctx.creatingBarName;
      if (creating.empty()) {
        row->addChild(makeManagementButton(
            i18n::tr("settings.entities.bar.new"), ButtonVariant::Default, scale,
            [&creating, next = nextAvailableBarName(ctx.config), requestRebuild = ctx.requestRebuild] {
              creating = next;
              requestRebuild();
            }
        ));
        return row;
      }

      Input* inputPtr = nullptr;
      row->addChild(
          ui::input({
              .out = &inputPtr,
              .value = creating,
              .placeholder = i18n::tr("settings.entities.bar.id-placeholder"),
              .fontSize = Style::fontSizeBody * scale,
              .controlHeight = Style::controlHeight * scale,
              .horizontalPadding = Style::spaceSm * scale,
              .width = kNewNameWidth * scale,
              .height = Style::controlHeight * scale,
          })
      );
      const auto doCreate = [names = ctx.barNames, create = ctx.createBar, inputPtr](const std::string& rawName) {
        const std::string name = normalizedConfigId(rawName);
        if (!isValidConfigId(name) || std::ranges::contains(names, name)) {
          inputPtr->setInvalid(true);
          return;
        }
        create(name);
      };
      inputPtr->setOnChange([&creating, inputPtr](const std::string& value) {
        creating = value;
        inputPtr->setInvalid(false);
      });
      inputPtr->setOnSubmit(doCreate);
      row->addChild(makeManagementButton(
          i18n::tr("settings.entities.bar.create"), ButtonVariant::Primary, scale,
          [doCreate, inputPtr] { doCreate(inputPtr->value()); }
      ));
      row->addChild(makeManagementButton(
          i18n::tr("common.actions.cancel"), ButtonVariant::Ghost, scale,
          [&creating, requestRebuild = ctx.requestRebuild] {
            creating.clear();
            requestRebuild();
          }
      ));
      return row;
    }

    void addMonitorManagement(Flex& content, SettingsBarManagementContext& ctx) {
      if (ctx.searchQuery.empty()
          && ctx.part == "bar"
          && ctx.selectedBar != nullptr
          && ctx.selectedMonitorOverride != nullptr
          && ctx.configService != nullptr
          && isOverrideOnlyMonitorOverride(
              *ctx.configService, ctx.selectedBar->name, ctx.selectedMonitorOverride->match
          )) {
        const std::string barName = ctx.selectedBar->name;
        const std::string match = ctx.selectedMonitorOverride->match;
        const bool renaming =
            ctx.renamingMonitorOverrideBarName == barName && ctx.renamingMonitorOverrideMatch == match;
        auto* management = makeSection(content, match, ctx.scale);

        if (renaming) {
          Input* inputPtr = nullptr;
          auto input = ui::input({
              .out = &inputPtr,
              .value = match,
              .placeholder = i18n::tr("settings.entities.monitor-override.match-placeholder"),
              .fontSize = Style::fontSizeBody * ctx.scale,
              .controlHeight = Style::controlHeight * ctx.scale,
              .horizontalPadding = Style::spaceSm * ctx.scale,
              .width = 190.0F * ctx.scale,
              .height = Style::controlHeight * ctx.scale,
              .flexGrow = 1.0F,
          });

          std::vector<std::string> existingMatches;
          existingMatches.reserve(ctx.selectedBar->monitorOverrides.size());
          for (const auto& monitorOverride : ctx.selectedBar->monitorOverrides) {
            if (monitorOverride.match != match) {
              existingMatches.push_back(monitorOverride.match);
            }
          }

          auto doRename = [&renamingMonitorOverrideBarName = ctx.renamingMonitorOverrideBarName,
                           &renamingMonitorOverrideMatch = ctx.renamingMonitorOverrideMatch, barName, match,
                           renameMonitorOverride = ctx.renameMonitorOverride, inputPtr,
                           existingMatches = std::move(existingMatches),
                           requestRebuild = ctx.requestRebuild](const std::string& rawMatch) {
            const std::string newMatch = normalizedConfigId(rawMatch);
            if (newMatch == match) {
              renamingMonitorOverrideBarName.clear();
              renamingMonitorOverrideMatch.clear();
              inputPtr->setInvalid(false);
              requestRebuild();
              return;
            }
            if (newMatch.empty() || std::ranges::contains(existingMatches, newMatch)) {
              inputPtr->setInvalid(true);
              return;
            }
            inputPtr->setInvalid(false);
            renameMonitorOverride(barName, match, newMatch);
          };

          inputPtr->setOnChange([inputPtr](const std::string& /*value*/) { inputPtr->setInvalid(false); });
          inputPtr->setOnSubmit([doRename](const std::string& text) mutable { doRename(text); });

          management->addChild(
              ui::row(
                  {
                      .align = FlexAlign::Center,
                      .gap = Style::spaceXs * ctx.scale,
                  },
                  std::move(input),
                  makeManagementButton(
                      i18n::tr("settings.entities.monitor-override.rename-save"), ButtonVariant::Default, ctx.scale,
                      [doRename, inputPtr] mutable { doRename(inputPtr->value()); }
                  ),
                  makeManagementButton(
                      i18n::tr("common.actions.cancel"), ButtonVariant::Ghost, ctx.scale,
                      [&renamingMonitorOverrideBarName = ctx.renamingMonitorOverrideBarName,
                       &renamingMonitorOverrideMatch = ctx.renamingMonitorOverrideMatch,
                       requestRebuild = ctx.requestRebuild] {
                        renamingMonitorOverrideBarName.clear();
                        renamingMonitorOverrideMatch.clear();
                        requestRebuild();
                      }
                  )
              )
          );
        } else {
          management->addChild(
              ui::row(
                  {
                      .align = FlexAlign::Center,
                      .gap = Style::spaceXs * ctx.scale,
                  },
                  makeManagementButton(
                      i18n::tr("settings.entities.monitor-override.rename"), ButtonVariant::Ghost, ctx.scale,
                      [&renamingMonitorOverrideBarName = ctx.renamingMonitorOverrideBarName,
                       &renamingMonitorOverrideMatch = ctx.renamingMonitorOverrideMatch,
                       barName, match, requestRebuild = ctx.requestRebuild] {
                        renamingMonitorOverrideBarName = barName;
                        renamingMonitorOverrideMatch = match;
                        requestRebuild();
                      }
                  ),
                  makeManagementButton(
                      i18n::tr("settings.entities.monitor-override.delete"), ButtonVariant::Ghost, ctx.scale,
                      [confirmDelete = ctx.confirmDelete, deleteMonitorOverride = ctx.deleteMonitorOverride, barName,
                       match] {
                        confirmDelete(
                            i18n::tr("settings.entities.monitor-override.delete-confirm-title", "name", match),
                            i18n::tr("settings.entities.monitor-override.delete-confirm-desc"),
                            i18n::tr("settings.entities.monitor-override.delete"),
                            [deleteMonitorOverride, barName, match] { deleteMonitorOverride(barName, match); }
                        );
                      },
                      "trash"
                  )
              )
          );
        }
      }
    }

    void addDockMonitorManagement(Flex& content, SettingsBarManagementContext& ctx) {
      if (!ctx.searchQuery.empty()
          || ctx.part != "desktop-dock"
          || ctx.selectedDockMonitorOverride == nullptr
          || ctx.configService == nullptr
          || !isOverrideOnlyDockMonitorOverride(*ctx.configService, ctx.selectedDockMonitorOverride->tableName)) {
        return;
      }

      const std::string tableName = ctx.selectedDockMonitorOverride->tableName;
      const std::string match = ctx.selectedDockMonitorOverride->match;
      const bool renaming = ctx.renamingDockMonitorOverride == tableName;
      auto* management = makeSection(content, match, ctx.scale);

      if (renaming) {
        Input* inputPtr = nullptr;
        auto input = ui::input({
            .out = &inputPtr,
            .value = match,
            .placeholder = i18n::tr("settings.entities.monitor-override.match-placeholder"),
            .fontSize = Style::fontSizeBody * ctx.scale,
            .controlHeight = Style::controlHeight * ctx.scale,
            .horizontalPadding = Style::spaceSm * ctx.scale,
            .width = 190.0F * ctx.scale,
            .height = Style::controlHeight * ctx.scale,
            .flexGrow = 1.0F,
        });

        std::vector<std::string> existingMatches;
        const DockSettings& dock = dockSettings(ctx.config);
        existingMatches.reserve(dock.monitorOverrides.size());
        for (const auto& override : dock.monitorOverrides) {
          if (override.tableName != tableName) {
            existingMatches.push_back(override.match);
          }
        }

        auto doRename = [&renamingDockMonitorOverride = ctx.renamingDockMonitorOverride, tableName, match,
                         renameDockMonitorOverride = ctx.renameDockMonitorOverride, inputPtr,
                         existingMatches = std::move(existingMatches),
                         requestRebuild = ctx.requestRebuild](const std::string& rawMatch) {
          const std::string newMatch = normalizedConfigId(rawMatch);
          if (newMatch == match) {
            renamingDockMonitorOverride.clear();
            inputPtr->setInvalid(false);
            requestRebuild();
            return;
          }
          if (newMatch.empty() || std::ranges::contains(existingMatches, newMatch)) {
            inputPtr->setInvalid(true);
            return;
          }
          inputPtr->setInvalid(false);
          renameDockMonitorOverride(tableName, newMatch);
        };

        inputPtr->setOnChange([inputPtr](const std::string& /*value*/) { inputPtr->setInvalid(false); });
        inputPtr->setOnSubmit([doRename](const std::string& text) mutable { doRename(text); });
        management->addChild(
            ui::row(
                {.align = FlexAlign::Center, .gap = Style::spaceXs * ctx.scale}, std::move(input),
                makeManagementButton(
                    i18n::tr("settings.entities.monitor-override.rename-save"), ButtonVariant::Default, ctx.scale,
                    [doRename, inputPtr] mutable { doRename(inputPtr->value()); }
                ),
                makeManagementButton(
                    i18n::tr("common.actions.cancel"), ButtonVariant::Ghost, ctx.scale,
                    [&renamingDockMonitorOverride = ctx.renamingDockMonitorOverride,
                     requestRebuild = ctx.requestRebuild] {
                      renamingDockMonitorOverride.clear();
                      requestRebuild();
                    }
                )
            )
        );
        return;
      }

      management->addChild(
          ui::row(
              {.align = FlexAlign::Center, .gap = Style::spaceXs * ctx.scale},
              makeManagementButton(
                  i18n::tr("settings.entities.monitor-override.rename"), ButtonVariant::Ghost, ctx.scale,
                  [&renamingDockMonitorOverride = ctx.renamingDockMonitorOverride, tableName,
                   requestRebuild = ctx.requestRebuild] {
                    renamingDockMonitorOverride = tableName;
                    requestRebuild();
                  }
              ),
              makeManagementButton(
                  i18n::tr("settings.entities.monitor-override.delete"), ButtonVariant::Ghost, ctx.scale,
                  [confirmDelete = ctx.confirmDelete, deleteDockMonitorOverride = ctx.deleteDockMonitorOverride, match,
                   tableName] {
                    confirmDelete(
                        i18n::tr("settings.entities.monitor-override.delete-confirm-title", "name", match),
                        i18n::tr("settings.entities.monitor-override.delete-confirm-desc"),
                        i18n::tr("settings.entities.monitor-override.delete"),
                        [deleteDockMonitorOverride, tableName] { deleteDockMonitorOverride(tableName); }
                    );
                  },
                  "trash"
              )
          )
      );
    }

    void addBarManagement(Flex& content, SettingsBarManagementContext& ctx) {
      if (ctx.searchQuery.empty()
          && ctx.part == "bar"
          && ctx.selectedBar != nullptr
          && ctx.selectedMonitorOverride == nullptr
          && ctx.configService != nullptr
          && bars(ctx.config).size() > 1) {
        const std::string barName = ctx.selectedBar->name;
        const bool overrideOnly = isOverrideOnlyBar(*ctx.configService, barName);
        const bool canMoveUp = canMoveBarOverride(*ctx.configService, barName, -1);
        const bool canMoveDown = canMoveBarOverride(*ctx.configService, barName, 1);
        if (!overrideOnly && !canMoveUp && !canMoveDown) {
          return;
        }

        const bool renaming = overrideOnly && ctx.renamingBarName == barName;
        auto* management = makeSection(content, barName, ctx.scale);

        if (renaming) {
          Input* inputPtr = nullptr;
          auto input = ui::input({
              .out = &inputPtr,
              .value = barName,
              .placeholder = i18n::tr("settings.entities.bar.id-placeholder"),
              .fontSize = Style::fontSizeBody * ctx.scale,
              .controlHeight = Style::controlHeight * ctx.scale,
              .horizontalPadding = Style::spaceSm * ctx.scale,
              .width = 190.0F * ctx.scale,
              .height = Style::controlHeight * ctx.scale,
              .flexGrow = 1.0F,
          });

          auto doRename = [&renamingBarName = ctx.renamingBarName, config = ctx.config, barName,
                           renameBar = ctx.renameBar, inputPtr,
                           requestRebuild = ctx.requestRebuild](const std::string& rawName) {
            const std::string newName = normalizedConfigId(rawName);
            if (newName == barName) {
              renamingBarName.clear();
              inputPtr->setInvalid(false);
              requestRebuild();
              return;
            }
            if (!isValidConfigId(newName) || barNameExists(config, newName)) {
              inputPtr->setInvalid(true);
              return;
            }
            inputPtr->setInvalid(false);
            renameBar(barName, newName);
          };

          inputPtr->setOnChange([inputPtr](const std::string& /*value*/) { inputPtr->setInvalid(false); });
          inputPtr->setOnSubmit([doRename](const std::string& text) mutable { doRename(text); });

          management->addChild(
              ui::row(
                  {
                      .align = FlexAlign::Center,
                      .gap = Style::spaceXs * ctx.scale,
                  },
                  std::move(input),
                  makeManagementButton(
                      i18n::tr("settings.entities.bar.rename-save"), ButtonVariant::Default, ctx.scale,
                      [doRename, inputPtr] mutable { doRename(inputPtr->value()); }
                  ),
                  makeManagementButton(
                      i18n::tr("common.actions.cancel"), ButtonVariant::Ghost, ctx.scale,
                      [&renamingBarName = ctx.renamingBarName, requestRebuild = ctx.requestRebuild] {
                        renamingBarName.clear();
                        requestRebuild();
                      }
                  )
              )
          );
        } else {
          auto actionRow = ui::row({
              .align = FlexAlign::Center,
              .gap = Style::spaceXs * ctx.scale,
          });
          if (canMoveUp || canMoveDown) {
            actionRow->addChild(makeManagementButton(
                i18n::tr("settings.entities.bar.move-up"), ButtonVariant::Ghost, ctx.scale,
                [moveBar = ctx.moveBar, barName] { moveBar(barName, -1); }, "chevron-up", canMoveUp
            ));
            actionRow->addChild(makeManagementButton(
                i18n::tr("settings.entities.bar.move-down"), ButtonVariant::Ghost, ctx.scale,
                [moveBar = ctx.moveBar, barName] { moveBar(barName, 1); }, "chevron-down", canMoveDown
            ));
          }

          if (overrideOnly) {
            actionRow->addChild(makeManagementButton(
                i18n::tr("settings.entities.bar.rename"), ButtonVariant::Ghost, ctx.scale,
                [&renamingBarName = ctx.renamingBarName, barName, requestRebuild = ctx.requestRebuild] {
                  renamingBarName = barName;
                  requestRebuild();
                }
            ));
          }

          if (canDeleteBarOverride(*ctx.configService, barName)) {
            actionRow->addChild(makeManagementButton(
                i18n::tr("settings.entities.bar.delete"), ButtonVariant::Ghost, ctx.scale,
                [confirmDelete = ctx.confirmDelete, deleteBar = ctx.deleteBar, barName] {
                  confirmDelete(
                      i18n::tr("settings.entities.bar.delete-confirm-title", "name", barName),
                      i18n::tr("settings.entities.bar.delete-confirm-desc"), i18n::tr("settings.entities.bar.delete"),
                      [deleteBar, barName] { deleteBar(barName); }
                  );
                },
                "trash"
            ));
          }

          management->addChild(std::move(actionRow));
        }
      }
    }

  } // namespace

  void addSettingsBarPickers(Flex& content, const SettingsBarManagementContext& ctx) {
    const float scale = ctx.scale;
    auto pickers = pieces::pairs(scale);
    if (ctx.barNames.size() > 1 && ctx.selectedBar != nullptr) {
      std::vector<Choice> bars;
      for (const auto& name : ctx.barNames) {
        bars.push_back({.label = name, .key = name});
      }
      pickers->addChild(
          pieces::line(
              {}, i18n::tr("settings.bar-page.which"), makePicker(bars, ctx.selectedBar->name, scale, ctx.selectBar),
              scale
          )
      );
    }
    if (ctx.selectedBar != nullptr && !ctx.selectedBar->monitorOverrides.empty()) {
      std::vector<Choice> screens{{.label = i18n::tr("settings.bar-page.all-screens"), .key = {}}};
      for (const auto& own : ctx.selectedBar->monitorOverrides) {
        screens.push_back({.label = own.match, .key = own.match});
      }
      pickers->addChild(
          pieces::line(
              {}, i18n::tr("settings.bar-page.screen"),
              makePicker(
                  screens, ctx.selectedMonitorOverride != nullptr ? ctx.selectedMonitorOverride->match : std::string{},
                  scale, ctx.selectMonitorOverride
              ),
              scale
          )
      );
    }
    if (!pickers->children().empty()) {
      content.addChild(std::move(pickers));
    }
  }

  void addSettingsBarMakers(Flex& group, const SettingsBarManagementContext& ctx) {
    group.addChild(pieces::line({}, i18n::tr("settings.bar-page.another"), makeNewBar(ctx), ctx.scale));
    if (ctx.selectedBar != nullptr) {
      group.addChild(
          pieces::line(
              {}, i18n::tr("settings.bar-page.own"),
              makeManagementButton(
                  i18n::tr("settings.bar-page.pick-screen"), ButtonVariant::Default, ctx.scale,
                  [create = ctx.createMonitorOverride, bar = ctx.selectedBar->name] { create(bar); }
              ),
              ctx.scale
          )
      );
    }
  }

  void addSettingsBarManagement(Flex& content, SettingsBarManagementContext ctx) {
    addDockMonitorManagement(content, ctx);
    addMonitorManagement(content, ctx);
    addBarManagement(content, ctx);
  }

} // namespace settings
