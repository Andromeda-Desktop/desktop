#include "shell/settings/settings_content_notifications.h"

#include "i18n/i18n.h"
#include "notification/focus.h"
#include "notification/notification_filter.h"
#include "notification/notification_settings.h"
#include "shell/settings/notification_apps.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"
#include "app_catalog/desktop_entry.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <memory>
#include <string_view>
#include <utility>
#include <variant>

namespace settings {
  namespace {

    std::string text(std::string_view key) { return i18n::tr("settings.notifications-page." + std::string(key)); }

    // {"notification", "focus", id}: the row that opens a focus.
    bool opensFocus(const SettingEntry& row) {
      return row.path.size() == 3 && row.path[1] == "focus" && std::holds_alternative<ButtonSetting>(row.control);
    }

    void addFocuses(Flex& content, const RowPieces& page, const std::vector<const SettingEntry*>& rows) {
      const float scale = page.scale();
      const auto modes = focus::builtInFocuses();
      auto grid = pieces::thirds(scale);
      for (const SettingEntry* row : rows) {
        if (!opensFocus(*row)) {
          continue;
        }
        const auto mode = std::ranges::find(modes, row->path.back(), &focus::Focus::id);
        auto summary = ui::label({
            .text = row->subtitle,
            .fontSize = Style::fontSizeCaption * scale,
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxLines = 2,
        });
        page.add(
            *grid,
            pieces::app(
                page_rows::symbol(
                    mode != modes.end() ? std::string_view(mode->glyph) : std::string_view("moon"),
                    Tokens::spaceP20 * scale, ColorRole::Label2
                ),
                row->title, page_rows::chevronButton(row->title, scale, std::get<ButtonSetting>(row->control).action),
                std::move(summary), scale
            ),
            {row}
        );
      }
      if (!grid->children().empty()) {
        content.addChild(pieces::heading(text("focus"), scale));
        content.addChild(std::move(grid));
      }
    }

    // The apps with a rule: a switch for each, and its rule behind the arrow.
    void addApps(Flex& content, const RowPieces& page, const SettingEntry& row) {
      const float scale = page.scale();
      const auto& calls = page.factory().context();
      const auto rules = std::make_shared<std::vector<NotificationFilter>>(
          std::get<NotificationFiltersSetting>(row.control).items
      );
      normalizeNotificationFilterNames(*rules);
      const auto commit = [set = calls.setOverride, path = row.path, rules, rebuild = calls.requestContentRebuild] {
        normalizeNotificationFilterNames(*rules);
        set(path, overrideRows(*rules));
        rebuild();
      };

      const auto apps = desktopEntriesSnapshot();
      std::vector<std::string> listed;
      auto grid = pieces::pairs(scale);
      for (std::size_t i = 0; i < rules->size(); ++i) {
        const DesktopEntry* app = notification_apps::appOf(*apps, (*rules)[i]);
        const std::string name = notification_apps::title(*apps, (*rules)[i]);
        std::unique_ptr<Node> icon;
        if (app != nullptr) {
          listed.push_back(app->id);
          if (calls.appIcon) {
            icon = calls.appIcon(*app, Tokens::spaceP20 * scale);
          }
        }
        auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
        line->addChild(
            icon != nullptr ? std::move(icon) : page_rows::symbol("bell", Tokens::spaceP20 * scale, ColorRole::Label2)
        );
        line->addChild(page_rows::title(name, scale));
        line->addChild(
            ui::toggle({
                .checked = (*rules)[i].enabled,
                .scale = scale,
                .onChange =
                    [rules, i, commit](bool on) {
                      (*rules)[i].enabled = on;
                      commit();
                    },
                .configure =
                    [i](Toggle& toggle) {
                      toggle.setTabFocusKey("settings.notifications.filter." + std::to_string(i) + ".enabled");
                    },
            })
        );
        line->addChild(page_rows::chevronButton(name, scale, [open = calls.openNotificationFilterEntryEditor, i] {
          if (open) {
            open(i);
          }
        }));
        grid->addChild(pieces::line({}, {}, std::move(line), scale));
      }

      const auto add = [rules, commit](const std::string& id) {
        const auto entries = desktopEntriesSnapshot();
        if (const auto app = std::ranges::find(*entries, id, &DesktopEntry::id); app != entries->end()) {
          rules->push_back(notification_apps::ruleFor(*app));
          commit();
        }
      };
      auto acts = page_rows::plainButton(
          text("app-add"), ButtonVariant::Default, scale, [open = calls.openSearchPickerPopup, listed, add] {
            open(appPickerRequest(*desktopEntriesSnapshot(), listed, add));
          }
      );
      page.add(content, pieces::heading(text("apps"), scale, std::move(acts)), {&row});
      if (grid->children().empty()) {
        content.addChild(pieces::note(text("apps-none"), scale));
      } else {
        content.addChild(std::move(grid));
      }
    }

    // The apps that break through as small buttons that take themselves away, and one that adds another.
    std::unique_ptr<Flex> breaksThrough(const RowPieces& page, const SettingEntry& row) {
      const float scale = page.scale();
      const auto& calls = page.factory().context();
      const auto& setting = std::get<ListSetting>(row.control);
      const auto commit = [set = calls.setOverride, path = row.path,
                           rebuild = calls.requestContentRebuild](const std::vector<std::string>& apps) {
        set(path, apps);
        rebuild();
      };
      auto line =
          ui::row({.align = FlexAlign::Center, .wrap = true, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      for (const std::string& app : setting.items) {
        const auto known = std::ranges::find(setting.suggestedOptions, app, &SelectOption::value);
        line->addChild(
            ui::button({
                .text = known != setting.suggestedOptions.end() ? known->label : app,
                .glyph = "close",
                .fontSize = Style::fontSizeBody * scale,
                .glyphSize = Tokens::sizeSymbolInline * scale,
                .variant = ButtonVariant::Default,
                .tooltip = text("app-remove"),
                .minHeight = Tokens::sizeControlS * scale,
                .paddingV = 0.0F,
                .paddingH = Tokens::spaceP12 * scale,
                .radius = Style::scaledRadius(Tokens::radiusR8, scale),
                .onClick = [items = setting.items, app, commit]() mutable {
                  std::erase(items, app);
                  commit(items);
                },
            })
        );
      }
      if (setting.items.empty()) {
        auto none = pieces::note(text("breaks-none"), scale);
        return none;
      }
      return line;
    }

    std::unique_ptr<Node> addBreakButton(const RowPieces& page, const SettingEntry& row) {
      const auto& calls = page.factory().context();
      const auto& setting = std::get<ListSetting>(row.control);
      SearchPickerOpenRequest request{
          .title = i18n::tr("settings.app-picker.title"),
          .options = {},
          .selectedValue = {},
          .placeholder = i18n::tr("settings.app-picker.placeholder"),
          .emptyText = i18n::tr("settings.app-picker.empty"),
          .settingPath = {},
          .onSelect = [items = setting.items, set = calls.setOverride, path = row.path,
                       rebuild = calls.requestContentRebuild](const std::string& app) {
            auto next = items;
            next.push_back(app);
            set(path, std::move(next));
            rebuild();
          },
      };
      std::ranges::copy_if(setting.suggestedOptions, std::back_inserter(request.options), [&](const auto& option) {
        return !std::ranges::contains(setting.items, option.value);
      });
      return page_rows::plainButton(
          text("app-add"), ButtonVariant::Default, page.scale(),
          [open = calls.openSearchPickerPopup, request = std::move(request)] { open(request); }
      );
    }

    void addFocus(Flex& content, const RowPieces& page, std::string_view id) {
      const float scale = page.scale();
      const auto row = [&](std::string_view table, std::string_view key) {
        return page.row(
            std::string("notification.") + std::string(table) + "." + std::string(id) + "." + std::string(key)
        );
      };
      if (const auto* apps = row("focus", "apps"); apps != nullptr) {
        page.add(
            content,
            pieces::titled(
                text("breaks"), breaksThrough(page, *apps), scale, pieces::Room::Full, addBreakButton(page, *apps)
            ),
            {apps}
        );
      }
      page.line(content, row("focus", "calls"), text("calls"), "phone");
      auto also = pieces::pairs(scale);
      page.line(*also, row("focus", "repeated_calls"), text("calls-twice"));
      page.line(*also, row("focus", "time_sensitive"), text("alarms"));
      content.addChild(std::move(also));
      content.addChild(pieces::note(text("calls-twice-note"), scale));

      content.addChild(pieces::heading(text("schedule"), scale));
      auto times = pieces::pairs(scale);
      page.line(*times, row("focus_trigger", "start"), text("from"));
      page.line(*times, row("focus_trigger", "end"), text("until"));
      content.addChild(std::move(times));
      if (const auto* days = row("focus_trigger", "days"); days != nullptr) {
        page.add(content, pieces::titled(text("days"), page.several(*days), scale), {days});
      }
      content.addChild(pieces::note(text("schedule-note"), scale));
    }

  } // namespace

  void addSettingsNotifications(Flex& content, SettingsNotificationsContext ctx) {
    const std::vector<const SettingEntry*> rows = ctx.rows;
    const RowPieces page(*ctx.factory, std::move(ctx.rows));
    const float scale = page.scale();
    if (const auto tab = ctx.detail.find('\t'); tab != std::string::npos) {
      addFocus(content, page, std::string_view(ctx.detail).substr(tab + 1));
      return;
    }

    if (const auto* shown = page.row("notification.enable_daemon");
        shown != nullptr && !std::get<ToggleSetting>(shown->control).checked) {
      content.addChild(pieces::note(text("off-body"), scale));
    }
    auto top = pieces::pairs(scale);
    page.line(*top, page.row("notification.show_app_name"), text("app-name"));
    page.line(*top, page.row("notification.keep_dismissed_in_history"), text("keep"));
    page.line(*top, page.row("notification.history_retention_hours"), text("keep-for"));
    content.addChild(std::move(top));
    page.buttons(content, SettingsSection::Notifications);

    addFocuses(content, page, rows);
    if (const auto* apps = page.row("notification.filter"); apps != nullptr) {
      addApps(content, page, *apps);
    }

    auto levels = pieces::pairs(scale);
    page.line(*levels, page.row("osd.enabled"), text("levels-on"));
    page.line(*levels, page.row("osd.position"), text("levels-place"));
    if (!levels->children().empty()) {
      content.addChild(pieces::heading(text("levels"), scale));
      content.addChild(std::move(levels));
    }
  }

} // namespace settings
