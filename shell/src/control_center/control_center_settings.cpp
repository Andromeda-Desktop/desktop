#include "control_center/control_center_settings.h"

#include "config/config_types.h"
#include "control_center/control_center_settings_schema.h"

using namespace andromeda::config::schema;

namespace {

  const Schema<ControlCenterConfig::CalendarTabConfig>& calendarTabSchema() {
    static const Schema<ControlCenterConfig::CalendarTabConfig> s = {
        field(&ControlCenterConfig::CalendarTabConfig::showEventsCard, "show_events_card"),
        field(&ControlCenterConfig::CalendarTabConfig::nepaliCalendar, "nepali_calendar"),
        field(
            &ControlCenterConfig::CalendarTabConfig::showWeekNumbers, "show_week_numbers",
            RowSpec{
                .section = "calendar",
                .group = "general",
                .label = "services.calendar-week-numbers",
                .tags = "calendar week numbers iso",
            }
        ),
    };
    return s;
  }

} // namespace

const ControlCenterConfig& controlCenterSettings(const Config& config) {
  return config.features.get<ControlCenterConfig>();
}

const Schema<ControlCenterConfig::CalendarTabConfig>& calendarTabRowsSchema() { return calendarTabSchema(); }

const Schema<ControlCenterConfig>& controlCenterSettingsSchema() {
  static const Schema<ControlCenterConfig> s = {
      // Retired keys (no sidebar; the sheet has a fixed width): read and dropped so old configs load without a warning.
      retiredField<ControlCenterConfig>("sidebar"),
      retiredField<ControlCenterConfig>("sidebar_section"),
      retiredField<ControlCenterConfig>("width"),
      retiredField<ControlCenterConfig>("hidden_tabs"),
      retiredField<ControlCenterConfig>("show_shortcut_labels"),
      retiredField<ControlCenterConfig>("show_session_button"),
      retiredField<ControlCenterConfig>("circular_avatar"),
      retiredField<ControlCenterConfig>("show_avatar_border"),
      field(&ControlCenterConfig::quickTiles, "quick_tiles"),
      subTable(&ControlCenterConfig::calendarTab, "calendar", calendarTabSchema()),
      retiredField<ControlCenterConfig>("media"),
      retiredField<ControlCenterConfig>("shortcuts"),
  };
  return s;
}

const andromeda::config::FeatureSettings& controlCenterFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<ControlCenterConfig>(
      andromeda::config::RootPlace::AfterStore, "control_center", controlCenterSettingsSchema()
  );
  return feature;
}
