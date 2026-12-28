#include "idle/idle_settings.h"

#include "config/config_types.h"
#include "idle/idle_settings_schema.h"
#include "util/string_utils.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

using namespace andromeda::config::schema;

namespace {

  constexpr std::string_view kBehaviorKey = "behavior";
  constexpr std::string_view kBehaviorOrderKey = "behavior_order";

  const Schema<IdleBehavior>& idleBehaviorSchema() {
    static const Schema<IdleBehavior> s = {
        field(&IdleBehavior::enabled, "enabled"),
        field(&IdleBehavior::timeoutSeconds, "timeout"),
        field(&IdleBehavior::lockedTimeoutSeconds, "locked_timeout"),
        field(&IdleBehavior::power, "power"),
        // action is trimmed on read.
        custom<IdleBehavior>(
            "action",
            [](const toml::table& tbl, IdleBehavior& out, std::string_view parentPath, Diagnostics& diag) {
              if (auto v = tbl["action"].value<std::string>()) {
                out.action = StringUtils::trim(*v);
              } else {
                warnWrongType(tbl, "action", parentPath, diag, "a string");
              }
            },
            [](toml::table& tbl, const IdleBehavior& in) { tbl.insert_or_assign("action", in.action); }
        ),
        field(&IdleBehavior::command, "command"),
        field(&IdleBehavior::resumeCommand, "resume_command"),
        // Emitted only for a bare `suspend` that opts out of pre-suspend locking.
        custom<IdleBehavior>(
            "lock_before_suspend",
            [](const toml::table& tbl, IdleBehavior& out, std::string_view parentPath, Diagnostics& diag) {
              if (auto v = tbl["lock_before_suspend"].value<bool>()) {
                out.lockBeforeSuspend = *v;
              } else {
                warnWrongType(tbl, "lock_before_suspend", parentPath, diag, "a boolean");
              }
            },
            [](toml::table& tbl, const IdleBehavior& in) {
              if (in.action == "suspend" && !in.lockBeforeSuspend) {
                tbl.insert_or_assign("lock_before_suspend", false);
              }
            }
        ),
        finalize<IdleBehavior>([](IdleBehavior& b, std::string_view, Diagnostics&) { normalizeIdleBehaviorAction(b); }),
    };
    return s;
  }

  // Reading appends to the list, so the default rules cannot be the member's initializer.
  void resolveIdleSettings(IdleSettings& settings, const toml::table&, Diagnostics&) {
    if (settings.behaviors.empty()) {
      settings.behaviors = defaultIdleBehaviors();
    }
  }

} // namespace

std::vector<IdleBehavior> defaultIdleBehaviors() {
  // docs/qos.md §7: on battery the screen dims at 2 min, goes off at 3 min and the machine suspends at 15 min; on AC
  // the screen goes off at 10 min and the machine stays awake. On a locked session nobody reads the screen: it goes off
  // after 30 s on both.
  constexpr double kLockedScreenOffSeconds = 30;
  return {
      IdleBehavior{
          .name = "lock",
          .enabled = false,
          .timeoutSeconds = 600,
          .action = "lock",
          .command = "",
          .resumeCommand = "",
      },
      IdleBehavior{
          .name = "dim",
          .enabled = true,
          .timeoutSeconds = 120,
          .action = "dim",
          .command = "",
          .resumeCommand = "",
          .power = "battery",
      },
      IdleBehavior{
          .name = "screen-off",
          .enabled = true,
          .timeoutSeconds = 180,
          .action = "screen_off",
          .command = "",
          .resumeCommand = "",
          .lockedTimeoutSeconds = kLockedScreenOffSeconds,
          .power = "battery",
      },
      IdleBehavior{
          .name = "screen-off-ac",
          .enabled = true,
          .timeoutSeconds = 600,
          .action = "screen_off",
          .command = "",
          .resumeCommand = "",
          .lockedTimeoutSeconds = kLockedScreenOffSeconds,
          .power = "ac",
      },
      IdleBehavior{
          .name = "lock-and-suspend",
          .enabled = true,
          .timeoutSeconds = 900,
          .action = "lock_and_suspend",
          .command = "",
          .resumeCommand = "",
          .power = "battery",
      },
  };
}

OverrideRows overrideRows(const std::vector<IdleBehavior>& behaviors) {
  // The list order is kept beside the tables: their own order does not survive a round trip.
  OverrideRows out{.rows = {}, .orderKey = std::string(kBehaviorOrderKey)};
  for (const auto& item : behaviors) {
    if (item.name.empty()) {
      continue;
    }
    OverrideRow row{.name = item.name, .values = {{"enabled", item.enabled}, {"timeout", item.timeoutSeconds}}};
    if (item.lockedTimeoutSeconds > 0.0) {
      row.values.emplace_back("locked_timeout", item.lockedTimeoutSeconds);
    }
    if (item.power != "any") {
      row.values.emplace_back("power", item.power);
    }
    if (!item.action.empty()) {
      row.values.emplace_back("action", item.action);
    }
    if (!item.command.empty()) {
      row.values.emplace_back("command", item.command);
    }
    if (!item.resumeCommand.empty()) {
      row.values.emplace_back("resume_command", item.resumeCommand);
    }
    if (item.action == "suspend" && !item.lockBeforeSuspend) {
      row.values.emplace_back("lock_before_suspend", false);
    }
    out.rows.push_back(std::move(row));
  }
  return out;
}

void normalizeIdleBehaviorAction(IdleBehavior& behavior) {
  if (behavior.action == "suspend" && behavior.lockBeforeSuspend) {
    behavior.action = "lock_and_suspend";
  }
}

const IdleSettings& idleSettings(const Config& config) { return config.features.get<IdleSettings>(); }

const Schema<IdleSettings>& idleSettingsSchema() {
  static const Schema<IdleSettings> s = {
      field(
          &IdleSettings::onLeave, "on_leave",
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "power",
              .group = "idle",
              .label = "idle.on-leave",
              .tags = "presence sensor away walk leave lock dim",
              .segmented = true,
              .choices = {{"off", "settings.options.idle.on-leave.off"},
                          {"dim", "settings.options.idle.on-leave.dim"},
                          {"lock", "settings.options.idle.on-leave.lock"}},
              .hideWithout = RowSpec::Needs::PresenceSensor,
          }
      ),
      field(
          &IdleSettings::leaveDelaySeconds, "leave_delay_seconds", Range<std::int64_t>{5, 600},
          RowSpec{
              .kind = RowSpec::Kind::Stepper,
              .section = "power",
              .group = "idle",
              .label = "idle.leave-delay",
              .tags = "presence sensor away leave lock seconds",
              .range = {5.0, 300.0, 5.0},
              .hideWithout = RowSpec::Needs::PresenceSensor,
          }
      ),
      field(
          &IdleSettings::wakeOnApproach, "wake_on_approach",
          RowSpec{
              .section = "power",
              .group = "idle",
              .label = "idle.wake-on-approach",
              .tags = "presence sensor approach return wake screen",
              .hideWithout = RowSpec::Needs::PresenceSensor,
          }
      ),
      field(&IdleSettings::keepAwakeOnLid, "keep_awake_on_lid"),
      // behavior_order is emitted here (vector order); the actual reorder runs
      // last, after the behavior map has been read.
      custom<IdleSettings>(
          kBehaviorOrderKey, [](const toml::table&, IdleSettings&, std::string_view, Diagnostics&) {},
          [](toml::table& tbl, const IdleSettings& in) {
            toml::array order;
            for (const auto& b : in.behaviors) {
              if (!b.name.empty()) {
                order.push_back(b.name);
              }
            }
            tbl.insert_or_assign(kBehaviorOrderKey, std::move(order));
          }
      ),
      namedMap<IdleSettings, IdleBehavior>(
          &IdleSettings::behaviors, kBehaviorKey, idleBehaviorSchema(),
          [](IdleBehavior& b, std::string_view name) { b.name = std::string(name); },
          [](const IdleBehavior& b) { return b.name; }
      ),
      // Keyless finalizer: reorder behaviors to match behavior_order, leaving
      // any unlisted behaviors in their original relative order at the end.
      custom<IdleSettings>(
          "",
          [](const toml::table& tbl, IdleSettings& out, std::string_view parentPath, Diagnostics& diag) {
            const auto* orderArr = tbl[kBehaviorOrderKey].as_array();
            if (orderArr == nullptr) {
              warnWrongType(tbl, kBehaviorOrderKey, parentPath, diag, "an array of strings");
            }
            if (orderArr == nullptr || out.behaviors.empty()) {
              return;
            }
            std::vector<std::string> orderedNames;
            for (auto& name : readStringArray(*orderArr, joinPath(parentPath, kBehaviorOrderKey), diag)) {
              if (!name.empty()) {
                orderedNames.push_back(std::move(name));
              }
            }
            if (orderedNames.empty()) {
              return;
            }
            std::unordered_map<std::string, IdleBehavior> byName;
            for (auto& b : out.behaviors) {
              byName.insert_or_assign(b.name, std::move(b));
            }
            std::vector<IdleBehavior> ordered;
            ordered.reserve(byName.size());
            for (const auto& name : orderedNames) {
              auto it = byName.find(name);
              if (it == byName.end()) {
                continue;
              }
              ordered.push_back(std::move(it->second));
              byName.erase(it);
            }
            for (auto& [name, b] : byName) {
              (void)name;
              ordered.push_back(std::move(b));
            }
            out.behaviors = std::move(ordered);
          },
          [](toml::table&, const IdleSettings&) {}
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& idleFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<IdleSettings>(
      andromeda::config::RootPlace::AfterStore, "idle", idleSettingsSchema(), resolveIdleSettings, nullptr, nullptr,
      {.key = kBehaviorKey, .orderKey = kBehaviorOrderKey}
  );
  return feature;
}
