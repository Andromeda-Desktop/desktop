#include "shell/settings/idle_times.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <string_view>

namespace settings::idle_times {
  namespace {

    bool isKind(const IdleBehaviorConfig& rule, Kind kind) {
      switch (kind) {
      case Kind::ScreenOff:
        return rule.action == "screen_off";
      case Kind::Sleep:
        return rule.action == "suspend" || rule.action == "lock_and_suspend" || rule.action == "hibernate";
      case Kind::Lock:
        return rule.action == "lock";
      case Kind::Dim:
        return rule.action == "dim";
      }
      return false;
    }

    std::string_view actionFor(Kind kind) {
      switch (kind) {
      case Kind::ScreenOff:
        return "screen_off";
      case Kind::Sleep:
        return "lock_and_suspend";
      case Kind::Lock:
        return "lock";
      case Kind::Dim:
        return "dim";
      }
      return {};
    }

    std::string_view powerFor(Source source) {
      return source == Source::Battery ? "battery" : source == Source::Ac ? "ac" : "any";
    }

    // Which sources a rule runs on, as the idle manager decides it.
    bool covers(const IdleBehaviorConfig& rule, Source source) {
      return rule.power == "any" || (rule.power == "battery") == (source == Source::Battery);
    }

    bool runs(const IdleBehaviorConfig& rule) {
      return rule.enabled && std::isfinite(rule.timeoutSeconds) && rule.timeoutSeconds > 0.0;
    }

    std::string uniqueName(std::span<const IdleBehaviorConfig> rules, const std::string& base) {
      std::string name = base;
      for (int suffix = 2; std::ranges::contains(rules, name, &IdleBehaviorConfig::name); ++suffix) {
        name = std::format("{}-{}", base, suffix);
      }
      return name;
    }

    // Makes rule `index` safe to change for `source` alone: an any-power rule becomes a battery and an ac rule.
    std::size_t isolate(std::vector<IdleBehaviorConfig>& rules, std::size_t index, Source source, Source target) {
      if (target == Source::Both || rules[index].power != "any") {
        return index;
      }
      IdleBehaviorConfig ac = rules[index];
      rules[index].power = "battery";
      ac.power = "ac";
      ac.name = uniqueName(rules, ac.name + "-ac");
      rules.insert(rules.begin() + static_cast<std::ptrdiff_t>(index + 1), std::move(ac));
      return source == Source::Battery ? index : index + 1;
    }

    // The rule a new time goes to: the one in effect, else a stored one, the source's own first.
    std::size_t ruleToChange(std::span<const IdleBehaviorConfig> rules, Kind kind, Source source) {
      std::size_t chosen = rules.size();
      for (std::size_t i = 0; i < rules.size(); ++i) {
        if (isKind(rules[i], kind) && covers(rules[i], source) && runs(rules[i])
            && (chosen == rules.size() || rules[i].timeoutSeconds < rules[chosen].timeoutSeconds)) {
          chosen = i;
        }
      }
      if (chosen != rules.size()) {
        return chosen;
      }
      for (std::size_t i = 0; i < rules.size(); ++i) {
        if (isKind(rules[i], kind) && covers(rules[i], source)) {
          if (rules[i].power == powerFor(source)) {
            return i;
          }
          chosen = std::min(chosen, i);
        }
      }
      return chosen;
    }

    void writeSource(
        std::vector<IdleBehaviorConfig>& rules, Kind kind, Source source, Source target, double seconds
    ) {
      if (seconds <= 0.0) {
        for (std::size_t i = 0; i < rules.size(); ++i) {
          if (isKind(rules[i], kind) && covers(rules[i], source) && rules[i].enabled) {
            rules[isolate(rules, i, source, target)].enabled = false;
          }
        }
        return;
      }

      std::size_t chosen = ruleToChange(rules, kind, source);
      if (chosen == rules.size()) {
        const bool first = std::ranges::none_of(rules, [kind](const auto& rule) { return isKind(rule, kind); });
        const Source power = first ? target : source;
        std::string base = kind == Kind::ScreenOff ? "screen-off"
            : kind == Kind::Sleep                  ? "sleep"
                                                   : std::string(actionFor(kind));
        if (power != Source::Both) {
          base += "-" + std::string(powerFor(power));
        }
        rules.push_back(
            IdleBehaviorConfig{
                .name = uniqueName(rules, base),
                .enabled = true,
                .timeoutSeconds = seconds,
                .action = std::string(actionFor(kind)),
                .command = "",
                .resumeCommand = "",
                .power = std::string(powerFor(power)),
            }
        );
        return;
      }

      if (!runs(rules[chosen]) || rules[chosen].timeoutSeconds != seconds) {
        chosen = isolate(rules, chosen, source, target);
        rules[chosen].enabled = true;
        rules[chosen].timeoutSeconds = seconds;
      }
      const std::string kept = rules[chosen].name;
      for (std::size_t i = 0; i < rules.size(); ++i) {
        if (rules[i].name != kept && isKind(rules[i], kind) && covers(rules[i], source) && runs(rules[i])
            && rules[i].timeoutSeconds < seconds) {
          rules[isolate(rules, i, source, target)].enabled = false;
        }
      }
    }

  } // namespace

  double read(std::span<const IdleBehaviorConfig> rules, Kind kind, Source source) {
    double first = 0.0;
    for (const auto& rule : rules) {
      if (isKind(rule, kind) && covers(rule, source) && runs(rule) && (first == 0.0 || rule.timeoutSeconds < first)) {
        first = rule.timeoutSeconds;
      }
    }
    return first;
  }

  std::vector<IdleBehaviorConfig>
  write(std::vector<IdleBehaviorConfig> rules, Kind kind, Source source, double seconds) {
    if (source != Source::Both) {
      writeSource(rules, kind, source, source, seconds);
      return rules;
    }
    writeSource(rules, kind, Source::Battery, Source::Both, seconds);
    writeSource(rules, kind, Source::Ac, Source::Both, seconds);
    return rules;
  }

  bool dims(std::span<const IdleBehaviorConfig> rules, bool hasBattery) {
    return read(rules, Kind::Dim, Source::Ac) > 0.0 || (hasBattery && read(rules, Kind::Dim, Source::Battery) > 0.0);
  }

  std::vector<IdleBehaviorConfig> setDim(std::vector<IdleBehaviorConfig> rules, bool on, bool hasBattery) {
    if (!on) {
      return write(std::move(rules), Kind::Dim, Source::Both, 0.0);
    }
    const auto defaults = defaultIdleBehaviors();
    const double seconds =
        std::ranges::find(defaults, std::string(actionFor(Kind::Dim)), &IdleBehaviorConfig::action)->timeoutSeconds;
    for (const Source source : {Source::Battery, Source::Ac}) {
      if ((source == Source::Battery && !hasBattery) || read(rules, Kind::Dim, source) > 0.0) {
        continue;
      }
      if (const std::size_t stored = ruleToChange(rules, Kind::Dim, source); stored != rules.size()) {
        rules[stored].enabled = true;
        if (!runs(rules[stored])) {
          rules[stored].timeoutSeconds = seconds;
        }
      }
    }
    if (!dims(rules, hasBattery)) {
      // No stored rule runs on this machine: a battery rule on a machine without one stays as it is.
      const bool stored = std::ranges::any_of(rules, [](const auto& rule) { return isKind(rule, Kind::Dim); });
      return write(std::move(rules), Kind::Dim, stored ? Source::Ac : Source::Both, seconds);
    }
    return rules;
  }

  std::size_t customRuleCount(std::span<const IdleBehaviorConfig> rules) {
    return static_cast<std::size_t>(std::ranges::count_if(rules, [](const IdleBehaviorConfig& rule) {
      return rule.action == "command" && rule.enabled && (rule.timeoutSeconds > 0.0 || rule.lockedTimeoutSeconds > 0.0);
    }));
  }

} // namespace settings::idle_times
