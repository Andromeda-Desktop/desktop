#include "shell/settings/settings_bar_management.h"

#include "config/config_service.h"
#include "config/config_types.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_page_rows.h"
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
      return std::ranges::contains(cfg.bars, name, &BarConfig::name);
    }

    // One row in its own card: the name of the bar or display, then what the caller adds.
    Flex* makeSection(Flex& content, const std::string& name, float scale) {
      Flex* card = page_rows::addCard(content, scale);
      return static_cast<Flex*>(card->addChild(page_rows::labelRow({}, name, scale)));
    }

    std::string nextAvailableBarName(const Config& cfg) {
      for (int i = 1;; ++i) {
        std::string candidate = i == 1 ? "bar" : std::format("bar_{}", i);
        if (!barNameExists(cfg, candidate)) {
          return candidate;
        }
      }
    }

    // The page edits one bar: every bar by name when there are two or more, then a new one.
    void addBarPicker(Flex& content, SettingsBarManagementContext& ctx) {
      if (!ctx.searchQuery.empty() || ctx.part != "bar") {
        return;
      }
      const float scale = ctx.scale;
      auto row = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * scale,
          .fillWidth = true,
          .configure = [scale](Flex& container) { container.setPadding(0.0F, Style::spaceLg * scale); },
      });
      if (ctx.barNames.size() > 1) {
        for (const auto& name : ctx.barNames) {
          const bool active = ctx.selectedBar != nullptr && ctx.selectedBar->name == name;
          row->addChild(makeManagementButton(
              i18n::tr("settings.entities.bar.label", "name", name),
              active ? ButtonVariant::Primary : ButtonVariant::Default, scale,
              [select = ctx.selectBar, name] { select(name); }
          ));
        }
      }
      auto& creating = ctx.creatingBarName;
      if (creating.empty()) {
        row->addChild(makeManagementButton(
            i18n::tr("settings.entities.bar.new"), ButtonVariant::Ghost, scale,
            [&creating, next = nextAvailableBarName(ctx.config), requestRebuild = ctx.requestRebuild] {
              creating = next;
              requestRebuild();
            },
            "add"
        ));
        content.addChild(std::move(row));
        return;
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
              .width = 190.0F * scale,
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
          i18n::tr("settings.entities.bar.create"), ButtonVariant::Default, scale,
          [doCreate, inputPtr] { doCreate(inputPtr->value()); }
      ));
      row->addChild(makeManagementButton(
          i18n::tr("common.actions.cancel"), ButtonVariant::Ghost, scale,
          [&creating, requestRebuild = ctx.requestRebuild] {
            creating.clear();
            requestRebuild();
          }
      ));
      content.addChild(std::move(row));
    }

    // One bar, many displays: pick which display's settings the page edits. Rows a display customises carry a "Monitor"
    // badge; the rest show "Inherited".
    void addDisplayPicker(Flex& content, SettingsBarManagementContext& ctx) {
      if (!ctx.searchQuery.empty() || ctx.part != "bar" || ctx.selectedBar == nullptr) {
        return;
      }
      const float scale = ctx.scale;
      const std::string barName = ctx.selectedBar->name;
      const std::string_view selected =
          ctx.selectedMonitorOverride != nullptr ? std::string_view{ctx.selectedMonitorOverride->match} : "";
      auto row = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * scale,
          .fillWidth = true,
          .configure = [scale](Flex& container) { container.setPadding(0.0F, Style::spaceLg * scale); },
      });
      row->addChild(makeLabel(
          i18n::tr("settings.entities.monitor-override.picker"), Style::fontSizeBody * scale,
          colorSpecFromRole(ColorRole::Label2)
      ));
      const auto addChoice = [&](std::string label, std::string match) {
        const bool active = selected == match;
        row->addChild(makeManagementButton(
            std::move(label), active ? ButtonVariant::Primary : ButtonVariant::Default, scale,
            [select = ctx.selectMonitorOverride, match]() { select(match); }
        ));
      };
      addChoice(i18n::tr("settings.entities.monitor-override.all-displays"), {});
      for (const auto& monitorOverride : ctx.selectedBar->monitorOverrides) {
        addChoice(monitorOverride.match, monitorOverride.match);
      }
      row->addChild(makeManagementButton(
          i18n::tr("settings.entities.monitor-override.new"), ButtonVariant::Ghost, scale,
          [create = ctx.createMonitorOverride, barName]() { create(barName); }, "add"
      ));
      content.addChild(std::move(row));
    }

    void addMonitorManagement(Flex& content, SettingsBarManagementContext& ctx) {
      if (ctx.searchQuery.empty()
          && ctx.part == "bar"
          && ctx.selectedBar != nullptr
          && ctx.selectedMonitorOverride != nullptr
          && ctx.configService != nullptr
          && ctx.configService->isOverrideOnlyMonitorOverride(
              ctx.selectedBar->name, ctx.selectedMonitorOverride->match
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
          || !ctx.configService->isOverrideOnlyDockMonitorOverride(ctx.selectedDockMonitorOverride->tableName)) {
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
        existingMatches.reserve(ctx.config.dock.monitorOverrides.size());
        for (const auto& override : ctx.config.dock.monitorOverrides) {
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
          && ctx.config.bars.size() > 1) {
        const std::string barName = ctx.selectedBar->name;
        const bool overrideOnly = ctx.configService->isOverrideOnlyBar(barName);
        const bool canMoveUp = ctx.configService->canMoveBarOverride(barName, -1);
        const bool canMoveDown = ctx.configService->canMoveBarOverride(barName, 1);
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

          if (ctx.configService->canDeleteBarOverride(barName)) {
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

  void addSettingsBarManagement(Flex& content, SettingsBarManagementContext ctx) {
    addBarPicker(content, ctx);
    addDisplayPicker(content, ctx);
    addDockMonitorManagement(content, ctx);
    addMonitorManagement(content, ctx);
    addBarManagement(content, ctx);
  }

} // namespace settings
