#include "shell/settings/settings_content_notifications.h"

#include "i18n/i18n.h"
#include "notification/focus.h"
#include "notification/notification_filter.h"
#include "shell/settings/notification_apps.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"
#include "system/desktop_entry.h"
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

    // Off and each Focus as buttons side by side, the one that is on filled.
    std::unique_ptr<Flex> focusButtons(const SettingsNotificationsContext& ctx, float scale) {
      auto line = ui::row({
          .align = FlexAlign::Center,
          .wrap = true,
          .gap = Tokens::spaceP8 * scale,
          .paddingV = Tokens::spaceP12 * scale,
          .paddingH = Tokens::spaceP16 * scale,
          .fillWidth = true,
      });
      const auto add = [&](const std::string& id, std::string name, std::string glyph) {
        const float height = Tokens::sizeControlM * scale;
        line->addChild(
            ui::button({
                .text = std::move(name),
                .glyph = std::move(glyph),
                .fontSize = Style::fontSizeBody * scale,
                .glyphSize = Tokens::sizeSymbolInline * scale,
                .variant = ctx.focusOn == id ? ButtonVariant::Primary : ButtonVariant::Default,
                .minHeight = height,
                .paddingV = 0.0F,
                .paddingH = Tokens::spaceP12 * scale,
                .radius = height * 0.5F,
                .onClick = [set = ctx.setFocus, id] { set(id); },
            })
        );
      };
      add({}, text("focus-off"), "bell");
      for (const focus::Focus& mode : focus::builtInFocuses()) {
        add(mode.id, mode.id == "dnd" ? i18n::tr("control-center.detail.focus.dnd") : mode.name, mode.glyph);
      }
      return line;
    }

    std::string typed(const SettingEntry* row) {
      const auto* setting = row != nullptr ? std::get_if<TextSetting>(&row->control) : nullptr;
      return setting != nullptr ? setting->value : std::string{};
    }

    // The Focus to choose, when one comes on by itself, and each one's own rules behind "Set up".
    void addFocuses(
        Flex& content, const RowPieces& page, const SettingsNotificationsContext& ctx,
        const std::vector<const SettingEntry*>& rows
    ) {
      const float scale = page.scale();
      std::vector<const SettingEntry*> focuses;
      std::ranges::copy_if(rows, std::back_inserter(focuses), [](const SettingEntry* row) { return opensFocus(*row); });
      bool setUp = false;
      for (const SettingEntry* row : focuses) {
        setUp = page.opened(ctx.parts, "focus-setup", {row}) || setUp;
      }
      std::unique_ptr<Node> action;
      if (!focuses.empty()) {
        action = group::more(
            text("set-up"), text("set-up-name"), scale,
            [open = ctx.parts.open, rebuild = ctx.parts.rebuild] {
              *open = *open == "focus-setup" ? std::string{} : "focus-setup";
              rebuild();
            }
        );
      }
      Flex& card = group::add(content, text("focus"), scale, std::move(action));
      if (ctx.setFocus) {
        card.addChild(focusButtons(ctx, scale));
      }

      std::string when;
      std::function<void()> open;
      int more = 0;
      for (const SettingEntry* row : focuses) {
        const std::string id = row->path.back();
        const std::string start = typed(page.row("notification.focus_trigger." + id + ".start"));
        const std::string end = typed(page.row("notification.focus_trigger." + id + ".end"));
        if (start.empty() || end.empty()) {
          continue;
        }
        if (open) {
          ++more;
          continue;
        }
        when = i18n::tr("settings.notifications-page.on-at", "name", row->title, "from", start, "until", end);
        open = std::get<ButtonSetting>(row->control).action;
      }
      if (more > 0) {
        when = i18n::tr("settings.notifications-page.and-more", "first", when, "count", std::to_string(more));
      }
      if (!focuses.empty()) {
        if (!open) {
          when = text("never");
          open = std::get<ButtonSetting>(focuses.front()->control).action;
        }
        card.addChild(group::link(text("by-itself"), std::move(when), scale, std::move(open)));
      }
      group::rule(card, scale);

      if (setUp) {
        auto own = group::card(scale);
        for (const SettingEntry* row : focuses) {
          const auto modes = focus::builtInFocuses();
          const auto mode = std::ranges::find(modes, row->path.back(), &focus::Focus::id);
          auto line =
              group::link(row->title, row->subtitle, scale, std::get<ButtonSetting>(row->control).action);
          lead(*line, mode != modes.end() ? std::string_view(mode->glyph) : std::string_view("moon"), scale);
          page.add(*own, std::move(line), {row});
        }
        group::rule(*own, scale);
        content.addChild(std::move(own));
      }
    }

    // What an app's rule does, in a line.
    std::string ruleSummary(const NotificationFilterConfig& rule) {
      if (!rule.enabled) {
        return text("rule-off");
      }
      std::string summary = text(rule.showToast ? "rule-popups" : "rule-silent");
      const auto add = [&summary](const std::string& more) { summary += ", " + more; };
      if (rule.showToast && rule.playSound) {
        add(text("rule-sound"));
      }
      if (rule.saveHistory) {
        add(text("rule-kept"));
      }
      if (rule.bypassDnd) {
        add(text("rule-through"));
      }
      return summary;
    }

    // The apps with a rule: a switch for each, and its rule behind the arrow.
    void addApps(Flex& content, const RowPieces& page, const SettingEntry& row) {
      const float scale = page.scale();
      const auto& calls = page.factory().context();
      const auto rules = std::make_shared<std::vector<NotificationFilterConfig>>(
          std::get<NotificationFiltersSetting>(row.control).items
      );
      normalizeNotificationFilterNames(*rules);
      const auto commit = [set = calls.setOverride, path = row.path, rules, rebuild = calls.requestContentRebuild] {
        normalizeNotificationFilterNames(*rules);
        set(path, *rules);
        rebuild();
      };

      const auto apps = desktopEntriesSnapshot();
      std::vector<std::string> listed;
      std::vector<SelectOption> named;
      auto card = group::card(scale);
      for (std::size_t i = 0; i < rules->size(); ++i) {
        const DesktopEntry* app = notification_apps::appOf(*apps, (*rules)[i]);
        const std::string name = notification_apps::title(*apps, (*rules)[i]);
        named.push_back({.value = std::to_string(i), .label = name, .description = {}});
        std::unique_ptr<Node> icon;
        if (app != nullptr) {
          listed.push_back(app->id);
          if (calls.appIcon) {
            icon = calls.appIcon(*app, Tokens::spaceP24 * scale);
          }
        }
        auto ends = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
        ends->addChild(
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
        ends->addChild(page_rows::chevronButton(name, scale, [open = calls.openNotificationFilterEntryEditor, i] {
          if (open) {
            open(i);
          }
        }));
        auto line = group::row(name, std::move(ends), scale, ruleSummary((*rules)[i]));
        line->setGap(Tokens::spaceP12 * scale);
        line->insertChildAt(
            0,
            icon != nullptr ? std::move(icon) : page_rows::symbol("bell", Tokens::spaceP24 * scale, ColorRole::Label2)
        );
        card->addChild(std::move(line));
      }

      const auto add = [rules, commit](const std::string& id) {
        const auto entries = desktopEntriesSnapshot();
        if (const auto app = std::ranges::find(*entries, id, &DesktopEntry::id); app != entries->end()) {
          rules->push_back(notification_apps::ruleFor(*app));
          commit();
        }
      };
      auto acts = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
      // Past a screenful, one is found by name.
      constexpr std::size_t kSearchPast = 8;
      if (named.size() > kSearchPast) {
        SearchPickerOpenRequest find{
            .title = i18n::tr("settings.app-picker.title"),
            .options = std::move(named),
            .selectedValue = {},
            .placeholder = i18n::tr("settings.app-picker.placeholder"),
            .emptyText = i18n::tr("settings.app-picker.empty"),
            .settingPath = {},
            .onSelect = [edit = calls.openNotificationFilterEntryEditor](const std::string& index) {
              if (edit) {
                edit(static_cast<std::size_t>(std::stoul(index)));
              }
            },
        };
        acts->addChild(group::button(
            text("search"), ButtonVariant::Ghost, scale,
            [open = calls.openSearchPickerPopup, find = std::move(find)] { open(find); }
        ));
      }
      acts->addChild(group::button(
          text("app-add"), ButtonVariant::Ghost, scale, [open = calls.openSearchPickerPopup, listed, add] {
            open(appPickerRequest(*desktopEntriesSnapshot(), listed, add));
          }
      ));
      page.add(content, pieces::heading(text("apps"), scale, std::move(acts)), {&row});
      if (card->children().empty()) {
        content.addChild(pieces::note(text("apps-none"), scale));
      } else {
        group::rule(*card, scale);
        content.addChild(std::move(card));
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
      auto through = group::card(scale);
      page.words(*through, row("focus", "calls"), text("calls"));
      page.control(*through, row("focus", "repeated_calls"), text("calls-twice"));
      page.control(*through, row("focus", "time_sensitive"), text("alarms"));
      if (!through->children().empty()) {
        group::rule(*through, scale);
        content.addChild(std::move(through));
      }
      content.addChild(pieces::note(text("calls-twice-note"), scale));

      Flex& times = group::add(content, text("schedule"), scale);
      page.control(times, row("focus_trigger", "start"), text("from"));
      page.control(times, row("focus_trigger", "end"), text("until"));
      if (const auto* days = row("focus_trigger", "days"); days != nullptr) {
        page.add(times, group::row(text("days"), page.several(*days), scale), {days});
      }
      group::rule(times, scale);
      content.addChild(pieces::note(text("schedule-note"), scale));
    }

    std::string chosen(const SettingEntry* row) {
      const auto* select = row != nullptr ? std::get_if<SelectSetting>(&row->control) : nullptr;
      if (select == nullptr) {
        return {};
      }
      const auto option = std::ranges::find(select->options, select->selectedValue, &SelectOption::value);
      return option != select->options.end() ? option->label : select->selectedValue;
    }

    bool isOn(const SettingEntry* row) {
      const auto* toggle = row != nullptr ? std::get_if<ToggleSetting>(&row->control) : nullptr;
      return toggle != nullptr && toggle->checked;
    }

    // Pop-ups, what is kept, the volume and brightness pop-ups, and the way to the sounds and the lock screen.
    void addRest(Flex& content, const RowPieces& page, const SettingsNotificationsContext& ctx) {
      const float scale = page.scale();
      auto card = group::card(scale);
      const auto* names = page.row("notification.show_app_name");
      page.part(
          *card, ctx.parts, "popups", text("popups"), text(isOn(names) ? "with-names" : "without-names"), {names},
          [&](Flex& into) { page.control(into, names, text("app-name")); }, "bell"
      );
      const auto* keep = page.row("notification.keep_dismissed_in_history");
      const auto* hours = page.row("notification.history_retention_hours");
      page.part(
          *card, ctx.parts, "history", text("keep"), isOn(keep) ? chosen(hours) : text("not-kept"), {keep, hours},
          [&](Flex& into) {
            page.control(into, keep, text("keep-on"));
            page.control(into, hours, text("keep-for"));
          },
          "history"
      );
      const auto* levels = page.row("osd.enabled");
      const auto* place = page.row("osd.position");
      page.part(
          *card, ctx.parts, "levels", text("levels"),
          levels == nullptr || isOn(levels) ? chosen(place) : text("levels-off"), {levels, place},
          [&](Flex& into) {
            page.control(into, levels, text("levels-on"));
            page.control(into, place, text("levels-place"));
          },
          "volume"
      );
      if (ctx.openPage) {
        const auto link = [&](const char* name, const char* value, const char* target, const char* glyph) {
          auto line = group::link(text(name), text(value), scale, [open = ctx.openPage, target] { open(target); });
          lead(*line, glyph, scale);
          card->addChild(std::move(line));
        };
        link("sound", "sound-where", "sound", "music");
        link("locked", "locked-where", "lock-screen", "lock");
      }
      if (!card->children().empty()) {
        group::rule(*card, scale);
        content.addChild(std::move(card));
      }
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
    addFocuses(content, page, ctx, rows);
    if (const auto* apps = page.row("notification.filter"); apps != nullptr) {
      addApps(content, page, *apps);
    }
    addRest(content, page, ctx);
    page.buttons(content, SettingsSection::Notifications);
  }

} // namespace settings
