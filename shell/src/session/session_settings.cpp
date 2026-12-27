#include "session/session_settings.h"

#include "config/config_types.h"
#include "session/session_settings_schema.h"
#include "util/string_utils.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

using namespace andromeda::config::schema;

namespace {

  // command/label/glyph are stored trimmed-or-nullopt but always emitted (value_or("")).
  Field<SessionAction>
  sessionOptionalString(std::optional<std::string> SessionAction::* member, std::string_view key) {
    return custom<SessionAction>(
        key,
        [member, key](const toml::table& tbl, SessionAction& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::string>()) {
            const std::string trimmed = StringUtils::trim(*v);
            out.*member = trimmed.empty() ? std::optional<std::string>{} : std::optional<std::string>{trimmed};
          } else {
            warnWrongType(tbl, key, parentPath, diag, "a string");
          }
        },
        [member, key](toml::table& tbl, const SessionAction& in) {
          tbl.insert_or_assign(key, (in.*member).value_or(""));
        }
    );
  }

  // Trims; a present-but-empty value stays unset so it inherits the parent.
  template <typename Struct>
  Field<Struct> optionalTrimmedStringField(std::optional<std::string> Struct::* member, std::string_view key) {
    return custom<Struct>(
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::string>()) {
            std::string trimmed = StringUtils::trim(*v);
            if (!trimmed.empty()) {
              out.*member = std::move(trimmed);
            }
          } else {
            warnWrongType(tbl, key, parentPath, diag, "a string");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            tbl.insert_or_assign(key, *(in.*member));
          }
        }
    );
  }

  const Schema<SessionAction>& sessionActionSchema() {
    static const Schema<SessionAction> s = {
        custom<SessionAction>(
            "action",
            [](const toml::table& tbl, SessionAction& out, std::string_view parentPath, Diagnostics& diag) {
              if (auto v = tbl["action"].value<std::string>()) {
                out.action = StringUtils::toLower(StringUtils::trim(*v));
              } else {
                warnWrongType(tbl, "action", parentPath, diag, "a string");
              }
            },
            [](toml::table& tbl, const SessionAction& in) { tbl.insert_or_assign("action", in.action); }
        ),
        field(&SessionAction::enabled, "enabled"),
        sessionOptionalString(&SessionAction::command, "command"),
        sessionOptionalString(&SessionAction::label, "label"),
        sessionOptionalString(&SessionAction::glyph, "glyph"),
        enumField(&SessionAction::variant, "variant", kSessionActionButtonVariants),
        custom<SessionAction>(
            "shortcut",
            [](const toml::table& tbl, SessionAction& out, std::string_view parentPath, Diagnostics& diag) {
              if (auto v = tbl["shortcut"].value<std::string>()) {
                const std::string spec = StringUtils::trim(*v);
                if (!spec.empty()) {
                  out.shortcut = parseKeyChordSpec(spec);
                }
              } else {
                warnWrongType(tbl, "shortcut", parentPath, diag, "a string");
              }
            },
            [](toml::table& tbl, const SessionAction& in) {
              tbl.insert_or_assign(
                  "shortcut", in.shortcut.has_value() ? keyChordToString(*in.shortcut) : std::string{}
              );
            }
        ),
        custom<SessionAction>(
            "lockscreen_shortcut",
            [](const toml::table& tbl, SessionAction& out, std::string_view parentPath, Diagnostics& diag) {
              if (auto v = tbl["lockscreen_shortcut"].value<std::string>()) {
                const std::string spec = StringUtils::trim(*v);
                if (spec.empty()) {
                  return;
                }
                auto chord = parseKeyChordSpec(spec);
                if (chord.has_value() && isTextKeyChord(*chord)) {
                  diag.warn(
                      joinPath(parentPath, "lockscreen_shortcut"),
                      "\""
                          + spec
                          + "\" types text into the password field; use a non-printable key or a Ctrl/Alt chord"
                  );
                  return;
                }
                out.lockscreenShortcut = chord;
              } else {
                warnWrongType(tbl, "lockscreen_shortcut", parentPath, diag, "a string");
              }
            },
            [](toml::table& tbl, const SessionAction& in) {
              tbl.insert_or_assign(
                  "lockscreen_shortcut",
                  in.lockscreenShortcut.has_value() ? keyChordToString(*in.lockscreenShortcut) : std::string{}
              );
            }
        ),
        retiredField<SessionAction>("countdown_seconds"),
    };
    return s;
  }

  const Schema<SessionSettings::PowerConfig>& sessionPowerSchema() {
    using Power = SessionSettings::PowerConfig;
    static const Schema<Power> s = {
        optionalTrimmedStringField(&Power::suspend, "suspend"),
        optionalTrimmedStringField(&Power::reboot, "reboot"),
        optionalTrimmedStringField(&Power::shutdown, "shutdown"),
        optionalTrimmedStringField(&Power::hibernate, "hibernate"),
        optionalTrimmedStringField(&Power::suspendThenHibernate, "suspend_then_hibernate"),
    };
    return s;
  }

  void resolveSessionSettings(SessionSettings& settings, const toml::table& root, Diagnostics&) {
    const auto* shellTbl = root["shell"].as_table();
    const auto* sessionTbl = shellTbl != nullptr ? (*shellTbl)["session"].as_table() : nullptr;
    const bool configured = sessionTbl != nullptr && (*sessionTbl)["actions"].as_array() != nullptr;
    if (!configured && settings.actions.empty()) {
      settings.actions = defaultSessionActions();
    }
  }

  void mergeSessionTable(toml::table& base, const toml::table& overlay, andromeda::config::TableMergeFn mergeTable) {
    if (const auto* overlayActions = overlay["actions"].as_array()) {
      const auto* baseActions = base["actions"].as_array();
      if (baseActions == nullptr) {
        base.insert_or_assign("actions", *overlayActions);
      } else {
        toml::array merged;
        for (std::size_t index = 0; index < overlayActions->size(); ++index) {
          const toml::node& overlayNode = (*overlayActions)[index];
          const toml::table* overlayAction = overlayNode.as_table();
          const toml::table* baseAction = index < baseActions->size() ? (*baseActions)[index].as_table() : nullptr;
          if (overlayAction == nullptr || baseAction == nullptr) {
            merged.push_back(overlayNode);
            continue;
          }

          const auto baseName = (*baseAction)["action"].value<std::string>();
          const auto overlayName = (*overlayAction)["action"].value<std::string>();
          if (baseName != overlayName) {
            merged.push_back(overlayNode);
            continue;
          }

          toml::table mergedAction = *baseAction;
          mergeTable(mergedAction, *overlayAction);
          merged.push_back(std::move(mergedAction));
        }
        base.insert_or_assign("actions", std::move(merged));
      }
    }
    toml::table rest = overlay;
    rest.erase("actions");
    mergeTable(base, rest);
  }

} // namespace

std::vector<SessionAction> defaultSessionActions() {
  return {
      SessionAction{
          .action = "lock",
          .shortcut = KeyChord{.sym = XKB_KEY_1},
      },
      SessionAction{
          .action = "logout",
          .shortcut = KeyChord{.sym = XKB_KEY_2},
      },
      SessionAction{
          .action = "lock_and_suspend",
          .shortcut = KeyChord{.sym = XKB_KEY_3},
      },
      SessionAction{
          .action = "reboot",
          .shortcut = KeyChord{.sym = XKB_KEY_4},
      },
      SessionAction{
          .action = "shutdown",
          .variant = SessionActionButtonVariant::Destructive,
          .shortcut = KeyChord{.sym = XKB_KEY_5},
      },
  };
}

OverrideRows overrideRows(const std::vector<SessionAction>& actions) {
  OverrideRows out;
  for (const auto& item : actions) {
    if (item.action.empty()) {
      continue;
    }
    OverrideRow row{.name = {}, .values = {{"action", item.action}, {"enabled", item.enabled}}};
    if (item.command.has_value() && !item.command->empty()) {
      row.values.emplace_back("command", *item.command);
    }
    if (item.label.has_value() && !item.label->empty()) {
      row.values.emplace_back("label", *item.label);
    }
    if (item.glyph.has_value() && !item.glyph->empty()) {
      row.values.emplace_back("glyph", *item.glyph);
    }
    row.values.emplace_back("variant", std::string(enumToKey(kSessionActionButtonVariants, item.variant)));
    if (item.shortcut.has_value()) {
      row.values.emplace_back("shortcut", keyChordToString(*item.shortcut));
    }
    if (item.lockscreenShortcut.has_value()) {
      row.values.emplace_back("lockscreen_shortcut", keyChordToString(*item.lockscreenShortcut));
    }
    out.rows.push_back(std::move(row));
  }
  return out;
}

const SessionSettings& sessionSettings(const Config& config) {
  return config.shell.features.get<SessionSettings>();
}

const Schema<SessionSettings>& sessionSettingsSchema() {
  static const Schema<SessionSettings> s = {
      retiredField<SessionSettings>("grid"),
      arrayOf<SessionSettings, SessionAction>(
          &SessionSettings::actions, "actions", sessionActionSchema(),
          [](const SessionAction& a) { return !a.action.empty(); }
      ),
      subTable(&SessionSettings::power, "power", sessionPowerSchema()),
  };
  return s;
}

const andromeda::config::FeatureSettings& sessionFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<SessionSettings>(
      "shell", "session", "picture_text", sessionSettingsSchema(), resolveSessionSettings, nullptr, mergeSessionTable
  );
  return feature;
}
