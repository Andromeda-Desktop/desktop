#include "shell/settings/settings_content_power.h"

#include "core/process/process.h"
#include "dbus/andromeda/system_health_service.h"
#include "dbus/logind/power_config_service.h"
#include "dbus/power/power_profiles_service.h"
#include "dbus/upower/upower_service.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_power_use.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "system/activity_monitor.h"
#include "system/battery_impact.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace settings {
  namespace {

    constexpr float kAppRuleSelectWidth = 176.0F;
    constexpr float kThresholdSelectWidth = 96.0F;

    using namespace page_rows;

    std::string text(std::string_view key) { return i18n::tr("settings.power-page." + std::string(key)); }

    constexpr auto kLowPowerRule = "power.low_power_plan";

    std::string ruleLabel(const std::string& id) {
      if (id == kLowPowerRule) {
        return i18n::tr("settings.power.rule-low-power");
      }
      if (id == "battery.critical") {
        return i18n::tr("settings.power.rule-battery-critical");
      }
      if (id == "apps.drainer") {
        return i18n::tr("settings.power.rule-drainer");
      }
      if (id == "memory.relief") {
        return i18n::tr("settings.power.rule-memory");
      }
      if (id == "thermal.relief") {
        return i18n::tr("settings.power.rule-thermal");
      }
      if (id == "storage.low") {
        return i18n::tr("settings.power.rule-storage");
      }
      if (id == "storage.fs_errors") {
        return i18n::tr("settings.power.rule-fs-errors");
      }
      if (id == "storage.drive_failing") {
        return i18n::tr("settings.power.rule-drive-failing");
      }
      if (id == "network.captive_portal") {
        return i18n::tr("settings.power.rule-captive-portal");
      }
      if (id == "mode.presenting") {
        return i18n::tr("settings.power.rule-presenting");
      }
      if (id == "mode.leaving_home") {
        return i18n::tr("settings.power.rule-leaving-home");
      }
      if (id == "thermal.fps_cap") {
        return i18n::tr("settings.power.rule-thermal-fps");
      }
      if (id == "thermal.hot") {
        return i18n::tr("settings.power.rule-thermal-hot");
      }
      if (id == "battery.optimized_charging") {
        return i18n::tr("settings.power.rule-optimized-charging");
      }
      if (id == "power.wakeups") {
        return i18n::tr("settings.power.rule-wakeups");
      }
      if (id == "power.background_cpu") {
        return i18n::tr("settings.power.rule-background-cpu");
      }
      if (id == "memory.leak") {
        return i18n::tr("settings.power.rule-memory-leak");
      }
      if (id == "apps.crashed") {
        return i18n::tr("settings.power.rule-crashed");
      }
      if (id == "services.failed") {
        return i18n::tr("settings.power.rule-services-failed");
      }
      if (id == "startup.slow_boot") {
        return i18n::tr("settings.power.rule-slow-boot");
      }
      if (id == "startup.slow_login") {
        return i18n::tr("settings.power.rule-slow-login");
      }
      if (id == "battery.worn") {
        return i18n::tr("settings.power.rule-battery-worn");
      }
      if (id == "power.shallow_sleep") {
        return i18n::tr("settings.power.rule-shallow-sleep");
      }
      if (id == "power.sleep_stuck") {
        return i18n::tr("settings.power.rule-sleep-stuck");
      }
      if (id == "power.sleep_unfinished") {
        return i18n::tr("settings.power.rule-sleep-unfinished");
      }
      return i18n::tr("settings.power.rule-other");
    }

    std::unique_ptr<Flex> twoLines(std::string text, std::string sub, float scale) {
      auto lines = ui::column({.align = FlexAlign::Start, .justify = FlexJustify::Center, .flexGrow = 1.0F});
      lines->setMinHeight(Tokens::sizeRowTwo * scale);
      lines->addChild(ui::label({
          .text = std::move(text), .fontSize = Style::fontSizeBody * scale, .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
      }));
      lines->addChild(ui::label({
          .text = std::move(sub), .fontSize = Style::fontSizeCaption * scale, .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
      }));
      return lines;
    }

    // App Rules detail (mockup A note: Normal, Never throttle, Freeze when hidden): apps with a rule first, then the
    // other apps Activity knows, each with its rule.
    void addAppRules(Flex& content, SystemHealthService& health, const SettingsPowerContext& ctx) {
      const float scale = ctx.scale;
      static constexpr std::array<std::string_view, 3> kRules = {"normal", "never_throttle", "freeze_when_hidden"};
      std::vector<std::pair<std::string, std::string>> apps; // app id, name
      for (const auto& [appId, rule] : health.appRules()) {
        apps.emplace_back(appId, appId);
      }
      if (ctx.activity != nullptr) {
        for (const auto& activityRow : ctx.activity->activity().rows()) {
          if (activityRow.appId.empty() || activityRow.systemManager) {
            continue;
          }
          const std::string name = identityFor(activityRow).name;
          const auto known = std::ranges::find(apps, activityRow.appId, &std::pair<std::string, std::string>::first);
          if (known != apps.end()) {
            known->second = name;
          } else if (activityRow.hasWindow) {
            apps.emplace_back(activityRow.appId, name);
          }
        }
      }
      Flex* card = addCard(content, scale);
      if (apps.empty()) {
        auto r = row(scale);
        r->addChild(title(i18n::tr("settings.power.app-rules-empty"), scale));
        card->addChild(std::move(r));
        return;
      }
      std::vector<std::string> labels;
      for (const std::string_view rule : kRules) {
        labels.push_back(i18n::tr("settings.power.app-rule-" + std::string(rule)));
      }
      for (const auto& [appId, name] : apps) {
        const std::size_t current =
            static_cast<std::size_t>(std::ranges::find(kRules, health.appRule(appId)) - kRules.begin()) % kRules.size();
        auto r = row(scale);
        r->addChild(twoLines(name, appId, scale));
        r->addChild(ui::select({
            .options = labels,
            .selectedIndex = current,
            .fontSize = Style::fontSizeBody * scale,
            .controlHeight = Style::controlHeight * scale,
            .glyphSize = Style::fontSizeBody * scale,
            .width = kAppRuleSelectWidth * scale,
            .onSelectionChanged =
                [&health, appId, current](std::size_t index, std::string_view /*label*/) {
                  if (index != current && index < kRules.size()) {
                    health.setAppRule(appId, std::string(kRules[index]));
                  }
                },
        }));
        card->addChild(std::move(r));
      }
      addSettingsRowSeparators(*card, scale);
    }

    std::string entryTime(std::uint64_t usec) {
      const std::time_t when = static_cast<std::time_t>(usec / 1000000);
      const std::time_t now = std::time(nullptr);
      std::tm at{};
      std::tm today{};
      localtime_r(&when, &at);
      localtime_r(&now, &today);
      const std::string clock = std::format("{:02}:{:02}", at.tm_hour, at.tm_min);
      return at.tm_yday == today.tm_yday ? clock : i18n::tr("settings.power.yesterday", "time", clock);
    }

    std::string entryCause(const SystemExplainEntry& entry) {
      if (entry.note == "undo") {
        return i18n::tr("settings.power.cause-undo");
      }
      if (entry.note == "turned off") {
        return i18n::tr("settings.power.cause-turned-off");
      }
      if (entry.note.starts_with("you changed")) {
        return i18n::tr("settings.power.cause-you-mode");
      }
      for (const auto& [name, value] : entry.trigger) {
        if (name == "power.on_battery" && value == "false") {
          return i18n::tr("settings.power.cause-plugged");
        }
      }
      for (const auto& [name, value] : entry.trigger) {
        if (name == "battery.percent") {
          return i18n::tr("settings.power.cause-battery", "percent", value);
        }
      }
      return {};
    }

    // The Activity name of the app that owns `unit`, else the unit name.
    std::string appForUnit(const ActivityMonitor* activity, const std::string& unit) {
      if (activity != nullptr) {
        for (const auto& row : activity->activity().rows()) {
          if (std::ranges::contains(row.units, unit)) {
            return identityFor(row).name;
          }
        }
      }
      return unit;
    }

    // The sentence for a per-process alert episode: what the process did, or that it stopped.
    const char* processEventKey(const SystemExplainEntry& entry) {
      const bool on = entry.event == "started";
      if (entry.rule == "power.wakeups") {
        return on ? "settings.power.event-wakeups-on" : "settings.power.event-wakeups-off";
      }
      if (entry.rule == "power.background_cpu") {
        return on ? "settings.power.event-background-cpu-on" : "settings.power.event-background-cpu-off";
      }
      if (entry.rule == "memory.leak") {
        return on ? "settings.power.event-memory-leak-on" : "settings.power.event-memory-leak-off";
      }
      if (entry.rule == "memory.guard") {
        return on                       ? "settings.power.event-memory-guard-paused"
            : entry.note == "stopped" ? "settings.power.event-memory-guard-stopped"
                                      : "settings.power.event-memory-guard-resumed";
      }
      return nullptr;
    }

    // "What the desktop did" (docs/system-health.md §6): the last 24 h of rule actions, newest first, Undo while one
    // runs.
    void addWhatHappened(Flex& content, SystemHealthService& health, const ActivityMonitor* activity, float scale) {
      if (health.entries().empty()) {
        return;
      }
      auto list = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * scale});
      std::size_t shown = 0;
      for (const auto& entry : health.entries()) {
        if (++shown > 5) {
          break;
        }
        const char* key = entry.event == "started" ? "settings.power.event-on"
            : entry.event == "undone"              ? "settings.power.event-undone"
                                                   : "settings.power.event-off";
        std::string sub = entryTime(entry.timeUsec);
        if (const std::string cause = entryCause(entry); !cause.empty()) {
          sub += " · " + cause;
        }
        std::string title;
        if (const char* process = processEventKey(entry); process != nullptr) {
          // A process episode names its process "<comm> <pid>".
          const std::size_t space = entry.instance.rfind(' ');
          title = i18n::tr(process, "app", entry.instance.substr(0, space));
          if (space != std::string::npos) {
            sub += " · " + i18n::tr("settings.power.process-pid", "pid", entry.instance.substr(space + 1));
          }
        } else {
          std::string rule = ruleLabel(entry.rule);
          if (!entry.instance.empty()) {
            rule = i18n::tr("settings.power.rule-for-app", "rule", rule, "app", appForUnit(activity, entry.instance));
          }
          title = i18n::tr(key, "rule", rule);
        }
        auto r = row(scale);
        r->addChild(twoLines(std::move(title), std::move(sub), scale));
        if (health.running(entry)) {
          r->addChild(plainButton(i18n::tr("settings.power.undo"), ButtonVariant::Default, scale,
                                  [&health, id = entry.id] { health.undo(id); }));
        }
        list->addChild(std::move(r));
      }
      content.addChild(pieces::titled(i18n::tr("settings.power.what-happened"), std::move(list), scale));
    }

    // Labels for logind Handle* values; a value set outside Settings keeps its raw name.
    std::string handleLabel(const std::string& value) {
      static constexpr std::string_view kKnown[] = {"suspend", "hibernate", "suspend-then-hibernate", "lock", "ignore",
                                                    "poweroff"};
      if (std::ranges::contains(kKnown, value)) {
        return i18n::tr("settings.power.action." + value);
      }
      return value;
    }

    // A select that writes key=value through the root helper; disabled until the helper is installed.
    void addChoice(
        Flex& group, PowerConfigService& config, const std::string& label, const std::string& key,
        const std::vector<std::string>& values, const std::function<std::string(const std::string&)>& labelFor,
        const std::string& current, float scale
    ) {
      std::vector<std::string> labels;
      std::optional<std::size_t> selected;
      for (std::size_t i = 0; i < values.size(); ++i) {
        labels.push_back(labelFor(values[i]));
        if (values[i] == current) {
          selected = i;
        }
      }
      auto select = ui::select({
          .options = std::move(labels),
          .selectedIndex = selected,
          .clearSelection = !selected.has_value(),
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .glyphSize = Style::fontSizeBody * scale,
          .enabled = config.state().helperInstalled,
          .width = metrics::kSelectWidth * scale,
          .onSelectionChanged = [&config, key, values, current](std::size_t index, std::string_view /*label*/) {
            if (index < values.size() && values[index] != current) {
              config.set(key, values[index]);
            }
          },
      });
      group.addChild(pieces::line({}, label, std::move(select), scale));
    }

    void addHandle(
        Flex& group, PowerConfigService& config, std::string_view name, const std::string& key,
        const std::string& current, bool allowPoweroff, float scale
    ) {
      const PowerConfigState& state = config.state();
      std::vector<std::string> values{"suspend"};
      if (config.hibernateVerified()) {
        values.emplace_back("hibernate");
      }
      if (config.hibernateVerified() && state.canSuspendThenHibernate) {
        values.emplace_back("suspend-then-hibernate");
      }
      values.insert(values.end(), {"lock", "ignore"});
      if (allowPoweroff) {
        values.emplace_back("poweroff");
      }
      if (!current.empty() && !std::ranges::contains(values, current)) {
        values.push_back(current);
      }
      // The shell takes the power key from logind; its "poweroff" choice opens the power menu (hold shuts down).
      const auto label = key == "power-key"
          ? std::function<std::string(const std::string&)>([](const std::string& value) {
              return value == "poweroff" ? i18n::tr("settings.power.action.power-menu") : handleLabel(value);
            })
          : std::function<std::string(const std::string&)>(handleLabel);
      addChoice(group, config, text(name), key, values, label, current, scale);
    }

    // Shut down later through logind (ScheduleShutdown): the island counts down with Cancel, banners warn at 5 and 1 min.
    void addSchedule(Flex& group, PowerConfigService& config, float scale) {
      static constexpr int kMinutes[] = {30, 60, 120};
      const PowerConfigState& state = config.state();
      std::vector<std::string> labels{i18n::tr("settings.power.schedule-off")};
      for (const int minutes : kMinutes) {
        labels.push_back(i18n::tr("settings.power.schedule-in", "duration",
                                  formatDuration(std::chrono::minutes(minutes))));
      }
      std::optional<std::size_t> selected = 0;
      if (state.scheduledUsec > 0) {
        // A set time shows as itself; picking a duration replaces it.
        labels.push_back(i18n::tr("settings.power.schedule-at", "time",
                                  formatLocalUnixTime(static_cast<std::int64_t>(state.scheduledUsec / 1000000U), "{:%H:%M}")));
        selected = labels.size() - 1;
      }
      auto select =
          ui::select({
              .options = std::move(labels),
              .selectedIndex = selected,
              .fontSize = Style::fontSizeBody * scale,
              .controlHeight = Style::controlHeight * scale,
              .glyphSize = Style::fontSizeBody * scale,
              .width = metrics::kSelectWidth * scale,
              .onSelectionChanged = [&config](std::size_t index, std::string_view /*label*/) {
                if (index == 0) {
                  config.cancelScheduledShutdown();
                } else if (index <= std::size(kMinutes)) {
                  const auto when = std::chrono::system_clock::now() + std::chrono::minutes(kMinutes[index - 1]);
                  config.scheduleShutdown(
                      "poweroff",
                      static_cast<std::uint64_t>(
                          std::chrono::duration_cast<std::chrono::microseconds>(when.time_since_epoch()).count()
                      )
                  );
                }
              },
          });
      group.addChild(pieces::line({}, text("later"), std::move(select), scale));
    }

    void addButtons(Flex& group, PowerConfigService& config, float scale) {
      const PowerConfigState& state = config.state();
      addHandle(group, config, "power-button", "power-key", state.powerKey, true, scale);
      if (state.hasLid) {
        addHandle(group, config, "lid-battery", "lid-battery", state.lidBattery, false, scale);
        // Unset (logind returns "") follows HandleLidSwitch (logind.conf(5)).
        addHandle(
            group, config, "lid-power", "lid-power", state.lidPower.empty() ? state.lidBattery : state.lidPower, false,
            scale
        );
        addHandle(group, config, "lid-docked", "lid-docked", state.lidDocked, false, scale);
      }
      addSchedule(group, config, scale);
    }

    std::string gib(std::uint64_t bytes) { return std::format("{:.0f} GB", static_cast<double>(bytes) / (1ULL << 30)); }

    // How the computer sleeps, where it knows more than one way.
    void addSleepKinds(Flex& group, PowerConfigService& config, float scale) {
      const PowerConfigState& state = config.state();
      const auto modeLabel = [](const std::string& mode) {
        return mode == "s2idle" || mode == "shallow" || mode == "deep" ? i18n::tr("settings.power.sleep-mode-" + mode)
                                                                        : mode;
      };
      if (state.sleepModes.size() > 1) {
        addChoice(group, config, text("sleep-kind"), "sleep-mode", state.sleepModes, modeLabel, state.sleepMode, scale);
      } else if (!state.sleepMode.empty()) {
        group.addChild(pieces::line({}, text("sleep-kind"), valueText(modeLabel(state.sleepMode), scale), scale));
      }
      if (config.hibernateVerified() && state.canSuspendThenHibernate) {
        addChoice(
            group, config, text("hibernate-after"), "hibernate-delay", {"off", "30min", "1h", "2h", "3h"},
            [](const std::string& v) { return i18n::tr("settings.power.delay." + v); }, state.hibernateDelay, scale
        );
      }
    }

    // Each check names what blocks hibernation on this machine; swap below RAM size gets a fix (andromeda-power-config).
    void addHibernate(Flex& content, PowerConfigService& config, float scale) {
      const PowerConfigState& state = config.state();
      auto rows = ui::column({.align = FlexAlign::Stretch});
      Flex* card = rows.get();
      const bool swapOk = state.diskSwapBytes >= state.ramBytes;
      // logind's CanHibernate already checks that swap can hold the current memory; full-RAM swap is advice.
      const bool checksPass = !state.lockdown && state.resumeConfigured && !state.restartNeeded && state.canHibernate;
      // logind hibernates on these by itself; without a proven resume that can lose the session.
      std::vector<std::string> unsafeKeys;
      if (!config.hibernateVerified()) {
        const std::pair<const char*, const std::string*> handles[] = {
            {"lid-battery", &state.lidBattery}, {"lid-power", &state.lidPower},
            {"lid-docked", &state.lidDocked}, {"power-key", &state.powerKey}};
        for (const auto& [key, value] : handles) {
          if (*value == "hibernate" || *value == "suspend-then-hibernate") {
            unsafeKeys.emplace_back(key);
          }
        }
      }
      if (!unsafeKeys.empty()) {
        auto warnRow = row(scale);
        warnRow->addChild(title(i18n::tr("settings.power.unsafe-hibernate"), scale));
        if (state.helperInstalled) {
          warnRow->addChild(plainButton(i18n::tr("settings.power.use-sleep"), ButtonVariant::Default, scale,
                                        [&config, unsafeKeys] {
                                          for (const std::string& key : unsafeKeys) {
                                            config.set(key, "suspend");
                                          }
                                        }));
        }
        card->addChild(std::move(warnRow));
      }
      const char* status = config.hibernateVerified() ? "settings.power.hibernate-ready"
          : checksPass                                ? "settings.power.hibernate-needs-test"
                                                      : "settings.power.hibernate-not-ready";
      content.addChild(
          pieces::titled(
              i18n::tr("settings.power.hibernate"), std::move(rows), scale, pieces::Room::Full,
              valueText(i18n::tr(status), scale)
          )
      );
      if (state.lockdown) {
        addValueRow(
            *card, i18n::tr("settings.power.check-lockdown"), i18n::tr("settings.power.check-lockdown-on"), scale
        );
        return;
      }
      // Guided setup: numbered steps, each with its status or the one button that does it.
      int stepNumber = 0;
      const auto stepTitle = [&stepNumber](const std::string& text) {
        return i18n::tr("settings.power.step", "n", std::to_string(++stepNumber), "text", text);
      };
      const auto addStep = [&](const std::string& text, bool done, const std::string& action,
                               std::function<void()> onClick) {
        if (done || !state.helperInstalled) {
          addValueRow(*card, stepTitle(text),
                      done ? i18n::tr("settings.power.step-done") : i18n::tr("settings.power.check-resume-missing"),
                      scale);
          return;
        }
        auto r = row(scale);
        r->addChild(title(stepTitle(text), scale));
        r->addChild(plainButton(i18n::tr(action), ButtonVariant::Default, scale, std::move(onClick)));
        card->addChild(std::move(r));
      };
      const std::uint64_t neededGib = (state.ramBytes + (1ULL << 30) - 1) >> 30;
      addStep(i18n::tr("settings.power.check-swap", "swap", gib(state.diskSwapBytes), "ram", gib(state.ramBytes)), swapOk,
              "settings.power.make-swap", [&config, neededGib] { config.set("swapfile", std::to_string(neededGib)); });
      // UEFI + mkinitcpio: the systemd initramfs resumes from HibernateLocation, also from a swap file.
      const std::string resumeKey = state.canSwitchInitramfs ? "initramfs-systemd" : "resume-apply";
      addStep(i18n::tr("settings.power.check-resume"), state.resumeConfigured || state.restartNeeded,
              "settings.power.set-up-resume", [&config, resumeKey] { config.set(resumeKey, "auto"); });
      if (state.restartNeeded) {
        addStep(i18n::tr("settings.power.step-restart"), false, "settings.power.restart", [&config] { config.reboot(); });
      }
      // Exit 3: the helper does not support this setup; its reason tells the user what to do by hand.
      if (state.lastExit == 3 && !state.lastError.empty()) {
        addValueRow(*card, i18n::tr("settings.power.not-supported"), {}, scale);
        card->addChild(pieces::note(state.lastError, scale));
        if (!state.lastGuide.empty()) {
          auto guideRow = row(scale);
          guideRow->addChild(title(i18n::tr("settings.power.guide"), scale));
          guideRow->addChild(plainButton(i18n::tr("settings.power.open-guide"), ButtonVariant::Default, scale,
                                         [url = state.lastGuide] {
                                           (void)process::runAsync(std::vector<std::string>{"xdg-open", url});
                                         }));
          card->addChild(std::move(guideRow));
        }
      }
      if (!checksPass) {
        addValueRow(
            *card, stepTitle(i18n::tr("settings.power.trial-start")), i18n::tr("settings.power.trial-wait"), scale
        );
        return;
      }
      auto trialRow = row(scale);
      // An "ok" from before a kernel, command line or swap change counts as never tested.
      const std::string trialKey = config.hibernateVerified() ? "ok"
          : state.trial == "pending" || state.trial == "failed" ? state.trial
                                                                : "never";
      trialRow->addChild(title(stepTitle(i18n::tr("settings.power.trial-" + trialKey)), scale));
      if (trialKey == "never" || trialKey == "failed") {
        trialRow->addChild(plainButton(i18n::tr("settings.power.trial-start"), ButtonVariant::Default, scale,
                                       [&config] { config.startTrial(); }));
      }
      card->addChild(std::move(trialRow));
    }

    ColorRole levelColor(const UPowerState& state) {
      return state.percentage <= 10.0                                         ? ColorRole::Danger
          : state.percentage <= 20.0 && state.state != BatteryState::Charging ? ColorRole::Warning
                                                                              : ColorRole::Success;
    }

    // How full it is, drawn as wide as there is room, with a mark where charging stops.
    class LevelBar final : public PictureBox {
    public:
      LevelBar(double percent, std::optional<double> limit, ColorRole role, float scale) {
        const float height = Tokens::spaceP12 * scale;
        setFillWidth(true);
        setMinHeight(height);
        setRadius(height * 0.5F);
        setClipChildren(true);
        setFill(colorSpecFromRole(ColorRole::Fill2));
        setHitTestVisible(false);
        m_level = place(role, height, height * 0.5F);
        m_share = static_cast<float>(std::clamp(percent, 0.0, 100.0) / 100.0);
        if (limit.has_value() && *limit < 100.0) {
          m_mark = place(ColorRole::Label3, height, 0.0F);
          m_limit = static_cast<float>(*limit / 100.0);
        }
      }

    protected:
      void doLayout(Renderer& renderer) override {
        fit(width());
        PictureBox::doLayout(renderer);
      }
      void doArrange(Renderer& renderer, const LayoutRect& rect) override {
        fit(rect.width);
        PictureBox::doArrange(renderer, rect);
      }

    private:
      Box* place(ColorRole role, float height, float radius) {
        return static_cast<Box*>(addChild(
            ui::box({
                .fill = colorSpecFromRole(role),
                .radius = radius,
                .height = height,
                .participatesInLayout = false,
            })
        ));
      }
      void fit(float width) {
        const float height = m_level->height();
        m_level->setSize(m_share <= 0.0F ? 0.0F : std::max(height, width * m_share), height);
        if (m_mark != nullptr) {
          m_mark->setSize(Tokens::spaceP2, height);
          m_mark->setPosition(std::floor(width * m_limit), 0.0F);
        }
      }

      Box* m_level = nullptr;
      Box* m_mark = nullptr;
      float m_share = 0.0F;
      float m_limit = 1.0F;
    };

    // How full, for how long, and the figures of the range below.
    std::unique_ptr<Flex> batteryPiece(const UPowerDeviceInfo& battery, float scale) {
      const UPowerState& state = battery.state;
      const bool charging = state.state == BatteryState::Charging || state.state == BatteryState::PendingCharge;
      const std::int64_t seconds = charging ? state.timeToFull : state.timeToEmpty;
      auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * scale, .flexGrow = 1.0F});
      auto top = ui::row({.align = FlexAlign::End, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      top->addChild(
          ui::label({
              .text = std::format("{:.0f} %", state.percentage),
              .fontSize = Tokens::typeTitle1.size * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
              .flexGrow = 1.0F,
          })
      );
      if (seconds > 0) {
        top->addChild(valueText(
            i18n::tr(
                charging ? "control-center.power.time-to-full" : "control-center.power.time-to-empty", "time",
                formatDuration(std::chrono::seconds{seconds})
            ),
            scale
        ));
      }
      body->addChild(std::move(top));
      const UPowerChargeLimitState& limit = battery.chargeLimit;
      std::optional<double> stops;
      if (limit.supported && limit.enabled && limit.configuredEnd.has_value()) {
        stops = static_cast<double>(*limit.configuredEnd);
      }
      body->addChild(std::make_unique<LevelBar>(state.percentage, stops, levelColor(state), scale));
      body->addChild(ui::spacer());
      auto figures = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP16 * scale, .fillWidth = true});
      if (std::string full = power_use::lastFullCharge(); !full.empty()) {
        figures->addChild(power_use::figure(std::move(full), i18n::tr("settings.power.last-full-charge"), scale));
      }
      if (std::string draw = power_use::averageDraw(); !draw.empty()) {
        figures->addChild(power_use::figure(std::move(draw), i18n::tr("settings.power.average-draw"), scale));
      }
      if (!figures->children().empty()) {
        body->addChild(std::move(figures));
      }
      return pieces::titled(batteryStateLabel(state.state), std::move(body), scale);
    }

    // Three modes, each its symbol; what holds one back stands under them.
    std::unique_ptr<Flex> modePiece(PowerProfilesService& profiles, const SystemHealthService* health, float scale) {
      std::vector<pieces::PictureChoice> choices;
      for (const std::string_view id : powerProfileOrder()) {
        if (!std::ranges::contains(profiles.profiles(), id)) {
          continue;
        }
        const bool chosen = id == profiles.activeProfile();
        choices.push_back({
            .value = std::string(id),
            .label = profileLabel(id),
            .selected = chosen,
            .draw = [glyph = std::string(profileGlyphName(id)), chosen](float width) {
              Picture picture(width, pieces::kChoiceWidth, pieces::kChoiceHeight, Tokens::radiusR8);
              picture.symbol(
                  glyph, pieces::kChoiceWidth * 0.5F, pieces::kChoiceHeight * 0.5F, Tokens::spaceP20,
                  chosen ? ColorRole::AccentText : ColorRole::Label2
              );
              picture.root().setHitTestVisible(false);
              return picture.take();
            },
        });
      }
      if (choices.empty()) {
        return nullptr;
      }
      auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale});
      body->addChild(pieces::pictures(std::move(choices), scale, [&profiles](const std::string& id) {
        (void)profiles.setActiveProfile(id);
      }));
      if (!profiles.failedProfile().empty()) {
        body->addChild(
            pieces::note(
                i18n::tr("settings.power.mode-failed", "profile", profileLabel(profiles.failedProfile())), scale,
                ColorRole::Danger
            )
        );
      } else if (
          const std::string rule = health != nullptr ? health->limitedBy("power.profile") : std::string{}; !rule.empty()
      ) {
        body->addChild(pieces::note(i18n::tr("settings.power.limited-by", "rule", ruleLabel(rule)), scale));
      }
      return pieces::titled(text("mode"), std::move(body), scale);
    }

    // The battery level under which Power Saver takes over.
    std::unique_ptr<Flex> savePiece(SystemHealthService& health, float scale) {
      const SystemRule* rule = health.rule(kLowPowerRule);
      if (rule == nullptr || !rule->error.empty()) {
        return nullptr;
      }
      static constexpr int kThresholds[] = {10, 15, 20, 25, 30};
      std::vector<std::string> labels{i18n::tr("settings.power.low-power-off")};
      std::size_t current = 0;
      const auto pct = rule->params.find("low_pct");
      for (std::size_t i = 0; i < std::size(kThresholds); ++i) {
        labels.push_back(std::format("{} %", kThresholds[i]));
        if (rule->enabled && pct != rule->params.end() && std::lround(pct->second) == kThresholds[i]) {
          current = i + 1;
        }
      }
      return pieces::line(
          {}, text("save-below"),
          ui::select({
              .options = std::move(labels),
              .selectedIndex = current,
              .fontSize = Style::fontSizeBody * scale,
              .controlHeight = Style::controlHeight * scale,
              .glyphSize = Style::fontSizeBody * scale,
              .width = kThresholdSelectWidth * scale,
              .onSelectionChanged =
                  [&health, current](std::size_t index, std::string_view /*label*/) {
                    if (index == current) {
                      return;
                    }
                    if (index == 0) {
                      health.setRule(kLowPowerRule, false, {});
                    } else {
                      health.setRule(kLowPowerRule, true, {{"low_pct", static_cast<double>(kThresholds[index - 1])}});
                    }
                  },
          }),
          scale
      );
    }

    // What happens by itself with one source of power: names and choices under one title.
    void addSource(
        Flex& group, const RowPieces& page, std::string title,
        std::initializer_list<std::pair<const SettingEntry*, std::string_view>> choices
    ) {
      const float scale = page.scale();
      auto lines = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale});
      for (const auto& [entry, name] : choices) {
        if (entry != nullptr) {
          auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
          line->addChild(page_rows::title(text(name), scale));
          line->addChild(page.factory().makeEntryControl(*entry));
          lines->addChild(std::move(line));
        }
      }
      if (lines->children().empty()) {
        return;
      }
      const auto* c = choices.begin();
      page.add(group, pieces::titled(std::move(title), std::move(lines), scale), {c[0].first, c[1].first, c[2].first});
    }

    void addHealth(Flex& group, UPowerService& upower, const UPowerDeviceInfo& battery, float scale) {
      const UPowerChargeLimitState& limit = battery.chargeLimit;
      if (limit.supported && limit.enabledAvailable) {
        auto toggle = ui::toggle({
            .checked = limit.requestedEnabled.value_or(limit.enabled),
            .enabled = !limit.requestPending,
            .scale = scale,
            .onChange = [&upower, path = battery.path](bool on) { (void)upower.enableChargeThreshold(path, on); },
        });
        std::string name = limit.configuredEnd.has_value()
            ? i18n::tr("settings.power-page.limit-to", "percent", std::to_string(*limit.configuredEnd))
            : text("limit");
        if (limit.operationError == ChargeLimitOperationError::None) {
          group.addChild(pieces::line({}, std::move(name), std::move(toggle), scale));
        } else {
          const bool denied = limit.operationError == ChargeLimitOperationError::PermissionDenied;
          group.addChild(
              pieces::titled(
                  std::move(name),
                  pieces::note(
                      i18n::tr(denied ? "settings.power.limit-denied" : "settings.power.limit-failed"), scale,
                      ColorRole::Danger
                  ),
                  scale, pieces::Room::Tight, std::move(toggle)
              )
          );
        }
      }
      if (const auto health = battery.healthPercent(); health.has_value()) {
        group.addChild(
            pieces::line({}, text("capacity"), valueText(std::format("{:.0f} %", std::round(*health)), scale), scale)
        );
      }
      if (battery.chargeCycles >= 0) {
        group.addChild(pieces::line({}, text("cycles"), valueText(std::to_string(battery.chargeCycles), scale), scale));
      }
    }

    // How many apps have a rule of their own; opens the App Rules list.
    std::unique_ptr<Flex> rulesPiece(const SystemHealthService& health, const SettingsPowerContext& ctx) {
      const std::size_t custom = health.appRules().size();
      auto end = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * ctx.scale});
      end->addChild(valueText(
          custom == 0 ? i18n::tr("settings.power.app-rules-none")
                      : i18n::trp("settings.power.app-rules-custom", static_cast<long>(custom)),
          ctx.scale
      ));
      if (ctx.openDetail) {
        end->addChild(chevronButton(text("rules"), ctx.scale, [open = ctx.openDetail] {
          open("app-rules:" + i18n::tr("settings.power.app-rules"));
        }));
      }
      return pieces::line({}, text("rules"), std::move(end), ctx.scale);
    }

  } // namespace

  void addSettingsPower(Flex& content, const SettingsPowerContext& ctx) {
    const float scale = ctx.scale;
    if (ctx.detail.starts_with("app-rules:")) {
      if (ctx.health != nullptr) {
        addAppRules(content, *ctx.health, ctx);
      }
      return;
    }
    const RowPieces page(*ctx.factory, ctx.rows);
    const UPowerDeviceInfo* battery = ctx.upower != nullptr ? ctx.upower->defaultSystemBattery() : nullptr;
    if (battery != nullptr && !battery->isPresent) {
      battery = nullptr;
    }
    const auto under = [&](std::string_view heading, std::unique_ptr<Flex> group) {
      if (!group->children().empty()) {
        content.addChild(pieces::heading(text(heading), scale));
        content.addChild(std::move(group));
      }
    };

    // The battery, and beside it how it is spent.
    std::unique_ptr<Flex> mode;
    if (ctx.profiles != nullptr && ctx.profiles->hasStateSnapshot()) {
      mode = modePiece(*ctx.profiles, ctx.health, scale);
    }
    std::unique_ptr<Flex> save = mode != nullptr && ctx.health != nullptr ? savePiece(*ctx.health, scale) : nullptr;
    auto first = pieces::pairs(scale);
    if (battery != nullptr) {
      power_use::fetch(ctx, *battery);
      first->addChild(batteryPiece(*battery, scale));
      auto side = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale});
      if (mode != nullptr) {
        mode->setFlexGrow(1.0F);
        side->addChild(std::move(mode));
      }
      if (save != nullptr) {
        side->addChild(std::move(save));
      }
      if (!side->children().empty()) {
        first->addChild(std::move(side));
      }
    } else {
      for (auto* piece : {&mode, &save}) {
        if (*piece != nullptr) {
          first->addChild(std::move(*piece));
        }
      }
    }
    if (!first->children().empty()) {
      content.addChild(std::move(first));
    }

    auto rest = pieces::pairs(scale);
    addSource(
        *rest, page, text("on-battery"),
        {{page.row("idle.behavior.screen_off.battery"), "screen-off"},
         {page.row("idle.behavior.sleep.battery"), "sleep"},
         {page.row("battery.profile_on_battery"), "switch-mode"}}
    );
    addSource(
        *rest, page, text("plugged-in"),
        {{page.row("idle.behavior.screen_off.ac"), "screen-off"},
         {page.row("idle.behavior.sleep.ac"), "sleep"},
         {page.row("battery.profile_on_ac"), "switch-mode"}}
    );
    page.line(*rest, page.row("idle.behavior.screen_off.always"), text("screen-off"));
    page.line(*rest, page.row("idle.behavior.sleep.always"), text("sleep"));
    page.line(*rest, page.row("idle.behavior.lock"), text("lock"));
    page.line(*rest, page.row("idle.behavior.dim"), text("dim"));
    under("rest", std::move(rest));
    auto away = pieces::pairs(scale);
    page.line(*away, page.row("idle.on_leave"), text("on-leave"));
    page.line(*away, page.row("idle.leave_delay_seconds"), text("leave-delay"));
    page.line(*away, page.row("idle.wake_on_approach"), text("wake"));
    if (!away->children().empty()) {
      content.addChild(std::move(away));
    }

    if (battery != nullptr) {
      content.addChild(pieces::heading(text("use"), scale, power_use::rangePicker(ctx, *battery)));
      power_use::add(content, ctx, *battery);
      auto health = pieces::pairs(scale);
      addHealth(*health, *ctx.upower, *battery, scale);
      page.line(*health, page.row("battery.warning_threshold"), text("warn-below"));
      under("health", std::move(health));
    }

    auto devices = pieces::pairs(scale);
    for (const auto* entry : ctx.rows) {
      if (entry->path.size() == 4 && entry->path[0] == "battery" && entry->path[1] == "device") {
        page.line(*devices, entry, entry->title);
      }
    }
    under("devices", std::move(devices));

    auto apps = pieces::pairs(scale);
    page.line(*apps, page.row("andromeda.general.optimize_background_apps"), text("background"));
    if (ctx.health != nullptr) {
      apps->addChild(rulesPiece(*ctx.health, ctx));
    }
    // Each has a line to say, so it takes the page's width.
    auto links = ui::column({});
    for (const auto* entry : ctx.rows) {
      if (entry->path.empty() && entry->group == "performance") {
        page.add(
            *links,
            pieces::titled(
                entry->title, pieces::note(entry->subtitle, scale), scale, pieces::Room::Tight,
                page.factory().makeEntryControl(*entry)
            ),
            {entry}
        );
      }
    }
    under("apps", std::move(apps));
    while (!links->children().empty()) {
      content.addChild(links->removeChild(links->children().front().get()));
    }

    // The menu's list beside the buttons that call it.
    auto buttons = pieces::pairs(scale);
    if (const auto* menu = page.row("shell.session.actions"); menu != nullptr) {
      auto list = ui::column({.align = FlexAlign::Stretch});
      addSessionActionRows(*list, page.factory(), *menu);
      page.add(*buttons, pieces::titled(text("menu"), std::move(list), scale), {menu});
    }
    if (ctx.powerConfig != nullptr) {
      auto side = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale});
      addButtons(*side, *ctx.powerConfig, scale);
      addSleepKinds(*side, *ctx.powerConfig, scale);
      buttons->addChild(std::move(side));
    }
    under("buttons", std::move(buttons));

    // Sentences and steps, which need the width.
    auto last = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale});
    if (ctx.health != nullptr) {
      addWhatHappened(*last, *ctx.health, ctx.activity, scale);
    }
    if (ctx.powerConfig != nullptr) {
      addHibernate(*last, *ctx.powerConfig, scale);
    }
    under("more", std::move(last));
  }

} // namespace settings
