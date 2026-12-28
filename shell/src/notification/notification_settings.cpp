#include "notification/notification_settings.h"

#include "config/config_types.h"
#include "notification/notification_filter.h"
#include "notification/notification_settings_schema.h"
#include "util/string_utils.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

using namespace andromeda::config::schema;

namespace {

  const Schema<NotificationFilter>& notificationFilterSchema() {
    static const Schema<NotificationFilter> s = {
        field(&NotificationFilter::enabled, "enabled"),
        custom<NotificationFilter>(
            "matches",
            [](const toml::table& tbl, NotificationFilter& out, std::string_view parentPath, Diagnostics& diag) {
              if (!out.match.empty()) {
                return;
              }
              const auto* arr = tbl["matches"].as_array();
              if (arr == nullptr) {
                warnWrongType(tbl, "matches", parentPath, diag, "an array of strings");
                return;
              }
              for (const auto& token : readStringArray(*arr, joinPath(parentPath, "matches"), diag)) {
                if (StringUtils::trim(token).empty()) {
                  continue;
                }
                out.match = normalizeNotificationMatchToken(token);
                return;
              }
            },
            [](toml::table&, const NotificationFilter&) {}
        ),
        field(&NotificationFilter::match, "match"),
        field(&NotificationFilter::matchContent, "match_content"),
        field(&NotificationFilter::showToast, "show_toast"),
        field(&NotificationFilter::saveHistory, "save_history"),
        field(&NotificationFilter::playSound, "play_sound"),
        field(&NotificationFilter::bypassDnd, "bypass_dnd"),
        field(&NotificationFilter::allowPermanent, "allow_permanent"),
        field(&NotificationFilter::overrideDuration, "override_duration"),
        field(&NotificationFilter::allowedUrgencies, "allowed_urgencies"),
        retiredField<NotificationFilter>("allow_critical"),
        finalize<NotificationFilter>([](NotificationFilter& filter, std::string_view, Diagnostics&) {
          filter.match = normalizeNotificationMatchToken(filter.match);
          filter.allowedUrgencies = normalizeFilterAllowedUrgencyStrings(filter.allowedUrgencies);
        }),
    };
    return s;
  }

  const Schema<FocusTrigger>& focusTriggerSchema() {
    static const Schema<FocusTrigger> s = {
        field(&FocusTrigger::focus, "focus"),
        field(&FocusTrigger::kind, "kind"),
        field(&FocusTrigger::days, "days"),
        field(&FocusTrigger::start, "start"),
        field(&FocusTrigger::end, "end"),
        field(&FocusTrigger::match, "match"),
    };
    return s;
  }

  const Schema<FocusRules>& focusRulesSchema() {
    static const Schema<FocusRules> s = {
        field(&FocusRules::wallpaper, "wallpaper"),
        field(&FocusRules::scheme, "scheme"),
        field(&FocusRules::bars, "bars"),
        field(&FocusRules::hideBadges, "hide_badges"),
        field(&FocusRules::apps, "apps"),
        field(&FocusRules::calls, "calls"),
        field(&FocusRules::repeatedCalls, "repeated_calls"),
        field(&FocusRules::timeSensitive, "time_sensitive"),
    };
    return s;
  }

} // namespace

OverrideRows overrideRows(const std::vector<NotificationFilter>& filters) {
  OverrideRows out{.rows = {}, .orderKey = "filter_order"};
  for (const auto& item : filters) {
    if (item.name.empty()) {
      continue;
    }
    OverrideRow row{.name = item.name, .values = {{"enabled", item.enabled}}};
    if (!item.match.empty()) {
      row.values.emplace_back("match", item.match);
    }
    if (!item.matchContent.empty()) {
      row.values.emplace_back("match_content", item.matchContent);
    }
    row.values.emplace_back("show_toast", item.showToast);
    row.values.emplace_back("save_history", item.saveHistory);
    row.values.emplace_back("play_sound", item.playSound);
    row.values.emplace_back("bypass_dnd", item.bypassDnd);
    row.values.emplace_back("allow_permanent", item.allowPermanent);
    if (item.overrideDuration.has_value()) {
      row.values.emplace_back("override_duration", static_cast<std::int64_t>(*item.overrideDuration));
    }
    if (!item.allowedUrgencies.empty()) {
      row.values.emplace_back("allowed_urgencies", item.allowedUrgencies);
    }
    out.rows.push_back(std::move(row));
  }
  return out;
}

const NotificationSettings& notificationSettings(const Config& config) {
  return config.features.get<NotificationSettings>();
}

const Schema<NotificationSettings>& notificationSettingsSchema() {
  static const Schema<NotificationSettings> s = {
      field(
          &NotificationSettings::enableDaemon, "enable_daemon",
          RowSpec{.section = "notifications", .group = "general", .label = "notifications.daemon", .tags = "dbus"}
      ),
      field(
          &NotificationSettings::showAppName, "show_app_name",
          RowSpec{.section = "notifications", .group = "general", .tags = "application identity header"}
      ),
      // Retired toast keys (the island shows every notification): read and dropped so old configs load without a
      // warning.
      retiredField<NotificationSettings>("position"),
      retiredField<NotificationSettings>("layer"),
      retiredField<NotificationSettings>("scale"),
      retiredField<NotificationSettings>("width"),
      retiredField<NotificationSettings>("background_opacity"),
      retiredField<NotificationSettings>("border"),
      retiredField<NotificationSettings>("border_color"),
      retiredField<NotificationSettings>("border_width"),
      retiredField<NotificationSettings>("follow_focused_output"),
      retiredField<NotificationSettings>("offset_x"),
      retiredField<NotificationSettings>("offset_y"),
      retiredField<NotificationSettings>("monitors"),
      retiredField<NotificationSettings>("collapse_on_dismiss"),
      retiredField<NotificationSettings>("max_visible"),
      field(
          &NotificationSettings::keepDismissedInHistory, "keep_dismissed_in_history",
          RowSpec{.section = "notifications", .group = "history", .tags = "history dismissed toast remove keep"}
      ),
      field(
          &NotificationSettings::historyRetentionHours, "history_retention_hours", Range<std::int64_t>{0, 8760},
          RowSpec{
              .kind = RowSpec::Kind::Stepper,
              .section = "notifications",
              .group = "notification-more",
              .tags = "history retention hours clear",
              .suffix = "h",
          }
      ),
      custom<NotificationSettings>(
          "blacklist",
          [](const toml::table& tbl, NotificationSettings& out, std::string_view parentPath, Diagnostics& diag) {
            if (!out.filters.empty()) {
              return;
            }
            const auto* arr = tbl["blacklist"].as_array();
            if (arr == nullptr) {
              warnWrongType(tbl, "blacklist", parentPath, diag, "an array of strings");
              return;
            }
            for (const auto& token : readStringArray(*arr, joinPath(parentPath, "blacklist"), diag)) {
              if (StringUtils::trim(token).empty()) {
                continue;
              }
              NotificationFilter filter;
              filter.match = normalizeNotificationMatchToken(token);
              filter.showToast = false;
              filter.saveHistory = false;
              filter.playSound = false;
              out.filters.push_back(std::move(filter));
            }
            normalizeNotificationFilterNames(out.filters);
          },
          [](toml::table&, const NotificationSettings&) {}
      ),
      retiredField<NotificationSettings>("blacklist_allow_critical"),
      custom<NotificationSettings>(
          "filter_order", [](const toml::table&, NotificationSettings&, std::string_view, Diagnostics&) {},
          [](toml::table& tbl, const NotificationSettings& in) {
            toml::array order;
            for (const auto& filter : in.filters) {
              if (!filter.name.empty()) {
                order.push_back(filter.name);
              }
            }
            if (!order.empty()) {
              tbl.insert_or_assign("filter_order", std::move(order));
            }
          }
      ),
      namedMap<NotificationSettings, NotificationFilter>(
          &NotificationSettings::filters, "filter", notificationFilterSchema(),
          [](NotificationFilter& filter, std::string_view name) { filter.name = std::string(name); },
          [](const NotificationFilter& filter) { return filter.name; }
      ),
      namedMap<NotificationSettings, FocusTrigger>(
          &NotificationSettings::focusTriggers, "focus_trigger", focusTriggerSchema(),
          [](FocusTrigger& trigger, std::string_view name) { trigger.name = std::string(name); },
          [](const FocusTrigger& trigger) { return trigger.name; }
      ),
      namedMap<NotificationSettings, FocusRules>(
          &NotificationSettings::focusFilters, "focus", focusRulesSchema(),
          [](FocusRules& rules, std::string_view name) { rules.name = std::string(name); },
          [](const FocusRules& rules) { return rules.name; }
      ),
      custom<NotificationSettings>(
          "",
          [](const toml::table& tbl, NotificationSettings& out, std::string_view parentPath, Diagnostics& diag) {
            if (const auto* arr = tbl["allowed_urgencies"].as_array()) {
              const std::vector<std::string> global = normalizeFilterAllowedUrgencyStrings(
                  readStringArray(*arr, joinPath(parentPath, "allowed_urgencies"), diag)
              );
              if (!global.empty()) {
                for (auto& filter : out.filters) {
                  if (filter.allowedUrgencies.empty()) {
                    filter.allowedUrgencies = global;
                  }
                }
              }
            } else {
              warnWrongType(tbl, "allowed_urgencies", parentPath, diag, "an array of strings");
            }

            const auto* orderArr = tbl["filter_order"].as_array();
            if (orderArr == nullptr) {
              warnWrongType(tbl, "filter_order", parentPath, diag, "an array of strings");
            }
            if (orderArr == nullptr || out.filters.empty()) {
              normalizeNotificationFilterNames(out.filters);
              return;
            }

            std::unordered_map<std::string, NotificationFilter> byName;
            byName.reserve(out.filters.size());
            for (auto& filter : out.filters) {
              if (!filter.name.empty()) {
                byName.emplace(filter.name, std::move(filter));
              }
            }

            std::vector<NotificationFilter> ordered;
            ordered.reserve(byName.size());
            std::unordered_set<std::string> placed;
            for (const auto& name : readStringArray(*orderArr, joinPath(parentPath, "filter_order"), diag)) {
              const auto it = byName.find(name);
              if (it == byName.end()) {
                continue;
              }
              ordered.push_back(std::move(it->second));
              placed.insert(name);
            }
            for (auto& [name, filter] : byName) {
              if (!placed.contains(name)) {
                ordered.push_back(std::move(filter));
              }
            }
            out.filters = std::move(ordered);
            normalizeNotificationFilterNames(out.filters);
          },
          [](toml::table&, const NotificationSettings&) {}
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& notificationFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<NotificationSettings>(
      andromeda::config::RootPlace::AfterStore, "notification", notificationSettingsSchema(), nullptr, nullptr, nullptr,
      {.key = "filter", .orderKey = "filter_order"}
  );
  return feature;
}
