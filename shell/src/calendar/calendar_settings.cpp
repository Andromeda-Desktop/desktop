#include "calendar/calendar_settings.h"

#include "calendar/calendar_settings_schema.h"
#include "config/config_types.h"
#include "config/schema/diagnostics.h"
#include "config/schema/ranges.h"
#include "util/string_utils.h"

#include <filesystem>

using namespace andromeda::config::schema;

const CalendarConfig& calendarSettings(const Config& config) { return config.features.get<CalendarConfig>(); }

namespace {

  // TOML key is "name" but the field is displayName.
  const Schema<CalendarConfig::Account>& calendarAccountSchema() {
    static const Schema<CalendarConfig::Account> s = {
        field(&CalendarConfig::Account::type, "type"),
        field(&CalendarConfig::Account::displayName, "name"),
        field(&CalendarConfig::Account::color, "color"),
        field(&CalendarConfig::Account::provider, "provider"),
        field(&CalendarConfig::Account::serverUrl, "server_url"),
        field(&CalendarConfig::Account::username, "username"),
        field(&CalendarConfig::Account::calendars, "calendars"),
        custom<CalendarConfig::Account>(
            "credential_source",
            [](const toml::table& table, CalendarConfig::Account& out, std::string_view parentPath, Diagnostics& diag) {
              const auto value = table["credential_source"].value<std::string>();
              if (!value.has_value()) {
                warnWrongType(table, "credential_source", parentPath, diag, "a string");
                return;
              }
              const std::string source = StringUtils::trim(*value);
              if (source == "secret-service") {
                out.credentialSource = CalendarCredentialSource::SecretService;
              } else if (source == "file") {
                out.credentialSource = CalendarCredentialSource::File;
              } else {
                diag.error(
                    joinPath(parentPath, "credential_source"), R"(credential_source must be "secret-service" or "file")"
                );
              }
            },
            [](toml::table& table, const CalendarConfig::Account& in) {
              table.insert_or_assign(
                  "credential_source", in.credentialSource == CalendarCredentialSource::File ? "file" : "secret-service"
              );
            }
        ),
        pathStringField(&CalendarConfig::Account::passwordFile, "password_file"),
        pathStringField(&CalendarConfig::Account::clientCertFile, "client_cert_file"),
        pathStringField(&CalendarConfig::Account::clientKeyFile, "client_key_file"),
        pathStringField(&CalendarConfig::Account::path, "path"),
        finalize<CalendarConfig::Account>([](CalendarConfig::Account& out, std::string_view parentPath,
                                             Diagnostics& diag) {
          if (out.type != "caldav") {
            if (!out.clientCertFile.empty()) {
              diag.error(joinPath(parentPath, "client_cert_file"), "client_cert_file is only valid for caldav");
            }
            if (!out.clientKeyFile.empty()) {
              diag.error(joinPath(parentPath, "client_key_file"), "client_key_file is only valid for caldav");
            }
          }
          if (out.type == "vdir" || out.type == "android") {
            if (out.credentialSource != CalendarCredentialSource::SecretService) {
              diag.error(joinPath(parentPath, "credential_source"), "credential_source is only valid for caldav");
            }
            if (!out.passwordFile.empty()) {
              diag.error(joinPath(parentPath, "password_file"), "password_file is only valid for caldav");
            }
            if (!out.username.empty()) {
              diag.error(joinPath(parentPath, "username"), "username is only valid for caldav");
            }
            if (!out.provider.empty()) {
              diag.error(joinPath(parentPath, "provider"), "provider is only valid for caldav");
            }
            if (!out.serverUrl.empty()) {
              diag.error(joinPath(parentPath, "server_url"), "server_url is not used for calendars on this computer");
            }
            return;
          }
          if (out.type == "ics") {
            if (out.serverUrl.empty()) {
              diag.error(joinPath(parentPath, "server_url"), "ics accounts require server_url (.ics file URL)");
            }
            if (out.credentialSource != CalendarCredentialSource::SecretService) {
              diag.error(joinPath(parentPath, "credential_source"), "credential_source is only valid for caldav");
            }
            if (!out.passwordFile.empty()) {
              diag.error(joinPath(parentPath, "password_file"), "password_file is only valid for caldav");
            }
            if (!out.username.empty()) {
              diag.error(joinPath(parentPath, "username"), "username is only valid for caldav");
            }
            if (!out.provider.empty()) {
              diag.error(joinPath(parentPath, "provider"), "provider is only valid for caldav");
            }
            return;
          }
          if (out.type != "caldav") {
            if (out.credentialSource != CalendarCredentialSource::SecretService) {
              diag.error(joinPath(parentPath, "credential_source"), "credential_source is only valid for caldav");
            }
            if (!out.passwordFile.empty()) {
              diag.error(joinPath(parentPath, "password_file"), "password_file is only valid for caldav");
            }
            return;
          }
          if (out.credentialSource == CalendarCredentialSource::File) {
            if (out.passwordFile.empty()) {
              diag.error(
                  joinPath(parentPath, "password_file"),
                  R"(caldav accounts with credential_source = "file" require password_file)"
              );
            } else if (!std::filesystem::path(out.passwordFile).is_absolute()) {
              diag.error(joinPath(parentPath, "password_file"), "password_file must resolve to an absolute path");
            }
          } else if (!out.passwordFile.empty()) {
            diag.error(joinPath(parentPath, "password_file"), R"(password_file requires credential_source = "file")");
          }
          if (!out.clientCertFile.empty() || !out.clientKeyFile.empty()) {
            if (out.clientCertFile.empty()) {
              diag.error(joinPath(parentPath, "client_key_file"), "client_key_file without client_cert_file");
            } else if (!std::filesystem::path(out.clientCertFile).is_absolute()) {
              diag.error(joinPath(parentPath, "client_cert_file"), "client_cert_file must resolve to an absolute path");
            }
            if (out.clientKeyFile.empty()) {
              diag.error(joinPath(parentPath, "client_cert_file"), "client_cert_file without client_key_file");
            } else if (!std::filesystem::path(out.clientKeyFile).is_absolute()) {
              diag.error(joinPath(parentPath, "client_key_file"), "client_key_file must resolve to an absolute path");
            }
          }
          if (out.provider.empty()) {
            diag.error(joinPath(parentPath, "provider"), R"(caldav accounts require provider = "icloud" or "custom")");
            return;
          }
          if (out.provider == "icloud") {
            if (!out.serverUrl.empty()) {
              diag.error(joinPath(parentPath, "server_url"), "icloud accounts use the built-in CalDAV server URL");
            }
            return;
          }
          if (out.provider == "custom") {
            if (out.serverUrl.empty()) {
              diag.error(joinPath(parentPath, "server_url"), "custom caldav accounts require server_url");
            }
            return;
          }
          diag.error(joinPath(parentPath, "provider"), "unknown caldav provider \"" + out.provider + "\"");
        }),
    };
    return s;
  }

} // namespace

const Schema<CalendarConfig::Reminders>& calendarRemindersSchema() {
  const auto reminder = [](std::string_view label, std::string_view tags, RowSpec::Kind kind = RowSpec::Kind::Toggle) {
    return RowSpec{.kind = kind, .section = "calendar", .group = "calendar-reminders", .label = label, .tags = tags};
  };
  static const Schema<CalendarConfig::Reminders> s = {
      field(
          &CalendarConfig::Reminders::enabled, "enabled",
          reminder("services.calendar-reminders", "calendar reminder notification alarm upcoming")
      ),
      field(
          &CalendarConfig::Reminders::defaultLeadMinutes, "default_lead_minutes", kReminderLeadMinutesRange,
          reminder(
              "services.calendar-reminder-lead", "calendar reminder lead minutes before default", RowSpec::Kind::Slider
          )
      ),
  };
  return s;
}

const Schema<CalendarConfig>& calendarSettingsSchema() {
  static const Schema<CalendarConfig> s = {
      field(
          &CalendarConfig::enabled, "enabled",
          RowSpec{
              .section = "calendar",
              .group = "general",
              .label = "services.calendar",
              .tags = "calendar events caldav google",
          }
      ),
      field(
          &CalendarConfig::dedupeEvents, "dedupe_events",
          RowSpec{
              .section = "calendar",
              .group = "general",
              .label = "services.calendar-dedupe-events",
              .tags = "calendar events duplicate merge",
          }
      ),
      subTable(&CalendarConfig::reminders, "reminders", calendarRemindersSchema()),
      namedMap<CalendarConfig, CalendarConfig::Account>(
          &CalendarConfig::accounts, "account", calendarAccountSchema(),
          [](CalendarConfig::Account& a, std::string_view id) { a.id = std::string(id); },
          [](const CalendarConfig::Account& a) { return a.id; }, true
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& calendarFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<CalendarConfig>(
      andromeda::config::RootPlace::AfterStore, "calendar", calendarSettingsSchema()
  );
  return feature;
}
