#include "shell/desktop/desktop_widget_factory.h"
#include "widgets/plugin_setting_specs.h"

#include "config/config_service.h"
#include "core/log.h"
#include "scripting/plugin_registry.h"
#include "scripting/plugin_runtime_context.h"
#include "shell/desktop/cards/battery_card.h"
#include "shell/desktop/cards/button_card.h"
#include "shell/desktop/cards/countdown_card.h"
#include "shell/desktop/cards/day_card.h"
#include "shell/desktop/cards/focus_card.h"
#include "shell/desktop/cards/month_card.h"
#include "shell/desktop/cards/music_card.h"
#include "shell/desktop/cards/notes_card.h"
#include "shell/desktop/cards/phone_card.h"
#include "shell/desktop/cards/photo_card.h"
#include "shell/desktop/cards/photo_card_model.h"
#include "shell/desktop/cards/private_card.h"
#include "shell/desktop/cards/quick_card.h"
#include "shell/desktop/cards/recent_card.h"
#include "shell/desktop/cards/system_card.h"
#include "shell/desktop/cards/text_card.h"
#include "shell/desktop/cards/volume_card.h"
#include "shell/desktop/cards/weather_card.h"
#include "shell/desktop/cards/world_clock_card.h"
#include "shell/desktop/desktop_widget_looks.h"
#include "shell/desktop/widget_catalogue.h"
#include "shell/desktop/glass_clock_widget.h"
#include "shell/desktop/widgets/desktop_audio_visualizer_widget.h"
#include "shell/desktop/widgets/desktop_button_widget.h"
#include "shell/desktop/widgets/desktop_calendar_widget.h"
#include "shell/desktop/widgets/desktop_clock_widget.h"
#include "shell/desktop/widgets/desktop_fancy_audio_visualizer_widget.h"
#include "shell/desktop/widgets/desktop_label_widget.h"
#include "shell/desktop/widgets/desktop_login_box_widget.h"
#include "shell/desktop/widgets/desktop_media_player_widget.h"
#include "shell/desktop/widgets/desktop_sticker_widget.h"
#include "shell/desktop/widgets/desktop_sysmon_widget.h"
#include "shell/desktop/widgets/desktop_volume_widget.h"
#include "shell/desktop/widgets/desktop_weather_widget.h"
#include "shell/desktop/widgets/plugin_desktop_widget.h"
#include "shell/shortcuts/shortcut_registry.h"
#include "shell/shortcuts/shortcut_services.h"
#include "system/format_units.h"
#include "ui/controls/button.h"

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

namespace {

  constexpr Logger kLog("desktop");

  std::string getStringSetting(
      const std::unordered_map<std::string, WidgetSettingValue>& settings, const std::string& key,
      const std::string& fallback = {}
  ) {
    const auto it = settings.find(key);
    if (it == settings.end()) {
      return fallback;
    }
    if (const auto* value = std::get_if<std::string>(&it->second)) {
      return *value;
    }
    return fallback;
  }

  float getFloatSetting(
      const std::unordered_map<std::string, WidgetSettingValue>& settings, const std::string& key, float fallback
  ) {
    const auto it = settings.find(key);
    if (it == settings.end()) {
      return fallback;
    }
    if (const auto* value = std::get_if<double>(&it->second)) {
      return static_cast<float>(*value);
    }
    if (const auto* value = std::get_if<std::int64_t>(&it->second)) {
      return static_cast<float>(*value);
    }
    return fallback;
  }

  int getIntSetting(
      const std::unordered_map<std::string, WidgetSettingValue>& settings, const std::string& key, int fallback
  ) {
    const auto it = settings.find(key);
    if (it == settings.end()) {
      return fallback;
    }
    if (const auto* value = std::get_if<std::int64_t>(&it->second)) {
      return static_cast<int>(*value);
    }
    if (const auto* value = std::get_if<double>(&it->second)) {
      return static_cast<int>(*value);
    }
    return fallback;
  }

  bool getBoolSetting(
      const std::unordered_map<std::string, WidgetSettingValue>& settings, const std::string& key, bool fallback
  ) {
    const auto it = settings.find(key);
    if (it == settings.end()) {
      return fallback;
    }
    if (const auto* value = std::get_if<bool>(&it->second)) {
      return *value;
    }
    return fallback;
  }

  ColorSpec getColorSpecSetting(
      const std::unordered_map<std::string, WidgetSettingValue>& settings, const std::string& key,
      const ColorSpec& fallback
  ) {
    const auto it = settings.find(key);
    if (it == settings.end()) {
      return fallback;
    }
    if (const auto* value = std::get_if<std::string>(&it->second)) {
      return colorSpecFromConfigString(*value, key);
    }
    return fallback;
  }

  std::optional<ColorSpec> getOptionalColorSpecSetting(
      const std::unordered_map<std::string, WidgetSettingValue>& settings, const std::string& key
  ) {
    const auto it = settings.find(key);
    if (it == settings.end()) {
      return std::nullopt;
    }
    const auto* value = std::get_if<std::string>(&it->second);
    if (value == nullptr || value->empty()) {
      return std::nullopt;
    }
    return colorSpecFromConfigString(*value, key);
  }

  constexpr float kDefaultBgRadius = 12.0F;
  constexpr float kDefaultBgPadding = 10.0F;

  std::optional<FancyAudioVisualizerMode>
  getFancyAudioVisualizerMode(const std::unordered_map<std::string, WidgetSettingValue>& settings) {
    const auto it = settings.find("visualization_mode");
    if (it == settings.end()) {
      return FancyAudioVisualizerMode::BarsRings;
    }
    const auto* value = std::get_if<std::string>(&it->second);
    if (value == nullptr) {
      kLog.warn("desktop widget factory: fancy_audio_visualizer visualization_mode must be a string");
      return std::nullopt;
    }
    if (*value == "bars")
      return FancyAudioVisualizerMode::Bars;
    if (*value == "wave")
      return FancyAudioVisualizerMode::Wave;
    if (*value == "rings")
      return FancyAudioVisualizerMode::Rings;
    if (*value == "bars_rings")
      return FancyAudioVisualizerMode::BarsRings;
    if (*value == "wave_rings")
      return FancyAudioVisualizerMode::WaveRings;
    if (*value == "all")
      return FancyAudioVisualizerMode::All;
    kLog.warn("desktop widget factory: invalid fancy_audio_visualizer visualization_mode '{}'", *value);
    return std::nullopt;
  }

  ButtonVariant getButtonVariant(const std::unordered_map<std::string, WidgetSettingValue>& settings) {
    const std::string value = getStringSetting(settings, "variant", "default");
    if (value == "primary") {
      return ButtonVariant::Primary;
    }
    if (value == "secondary") {
      return ButtonVariant::Secondary;
    }
    if (value == "destructive") {
      return ButtonVariant::Destructive;
    }
    if (value == "outline") {
      return ButtonVariant::Outline;
    }
    if (value == "ghost") {
      return ButtonVariant::Ghost;
    }
    return ButtonVariant::Default;
  }

  void applyCommonSettings(
      DesktopWidget& widget, const std::unordered_map<std::string, WidgetSettingValue>& settings,
      bool defaultBackground = true
  ) {
    if (getBoolSetting(settings, "background", defaultBackground)) {
      ColorSpec bgColor = getColorSpecSetting(settings, "background_color", colorSpecFromRole(ColorRole::SolidRegular));
      bgColor.alpha *= std::clamp(getFloatSetting(settings, "background_opacity", 0.8F), 0.0F, 1.0F);
      const float radius = getFloatSetting(settings, "background_radius", kDefaultBgRadius);
      const float padding = getFloatSetting(settings, "background_padding", kDefaultBgPadding);
      widget.setBackgroundStyle(bgColor, radius, padding);
    }
    // Stored on the widget and pushed onto its text nodes during layout(), so the chosen font
    // survives widget rebuilds (constructor settings bake in; this does not).
    widget.setFontFamily(getStringSetting(settings, "font_family", ""));
  }

} // namespace

DesktopWidgetFactory::DesktopWidgetFactory(DesktopWidgetRuntimeServices services)
    : m_lock(services.lock), m_calendar(services.calendar), m_lockCalendar(services.lockCalendar),
      m_platform(services.platform), m_pipewire(services.pipewire),
      m_pipewireSpectrum(services.pipewireSpectrum), m_weather(services.weather), m_location(services.location),
      m_mpris(services.mpris), m_httpClient(services.httpClient), m_sysmon(services.sysmon), m_upower(services.upower),
      m_link(services.link), m_focusTimer(services.focusTimer), m_shortcuts(services.shortcuts),
      m_dirWatcher(services.dirWatcher), m_notes(services.notes), m_phone(services.phone),
      m_notifications(services.notifications), m_thumbnails(services.thumbnails),
      m_screenshotFolder(std::move(services.screenshotFolder)), m_scriptDeps(services.scriptDeps) {}

std::unique_ptr<DesktopWidget> DesktopWidgetFactory::createCard(
    const std::string& type, const std::unordered_map<std::string, WidgetSettingValue>& settings, float contentScale,
    desktop_widgets::WidgetSize size
) const {
  // The cards have no mini design: one draws its small card into a mini box.
  const auto drawn = size == desktop_widgets::WidgetSize::Mini ? desktop_widgets::WidgetSize::Small : size;
  std::unique_ptr<DesktopWidget> widget;
  if (m_lock && desktop_edit::hiddenOnLock(type, settings)) {
    widget = std::make_unique<desktop_cards::PrivateCard>(drawn, desktop_edit::widgetName(type));
  } else if (desktop_clock::drawn(type, settings)) {
    // The clock has no card and no named size: its box is its own footprint.
    widget = std::make_unique<DesktopGlassClock>(desktop_clock::settingsFrom(type, settings), m_scriptDeps.configService);
  } else if (type == "weather" && m_weather != nullptr) {
    widget = std::make_unique<desktop_cards::WeatherCard>(drawn, *m_weather, m_location, m_scriptDeps.configService);
  } else if (type == "calendar") {
    widget = std::make_unique<desktop_cards::DayCard>(drawn, m_calendar, m_lockCalendar, m_scriptDeps.configService);
  } else if (type == "battery") {
    widget = std::make_unique<desktop_cards::BatteryCard>(
        drawn,
        desktop_cards::BatteryCard::Services{
            .upower = m_upower, .link = m_link, .config = m_scriptDeps.configService
        }
    );
  } else if (type == "media_player" && m_mpris != nullptr) {
    widget = std::make_unique<desktop_cards::MusicCard>(
        drawn,
        desktop_cards::MusicCard::Services{.mpris = *m_mpris, .platform = m_platform, .http = m_httpClient},
        getBoolSetting(settings, "hide_when_no_media", false)
    );
  } else if (type == "focus" && m_focusTimer != nullptr) {
    // One size, the small one: the card is a circle.
    widget = std::make_unique<desktop_cards::FocusCard>(
        *m_focusTimer, desktop_cards::focusLength(getIntSetting(settings, "minutes", 25))
    );
  } else if (type == "quick" && m_shortcuts != nullptr) {
    // One size, the mini one: a button is one circle.
    const std::string action = getStringSetting(settings, "action", "wifi");
    widget = std::make_unique<desktop_cards::QuickCard>(
        action, ShortcutRegistry::create(action, *m_shortcuts), m_scriptDeps.configService
    );
  } else if (type == "notes" && m_notes != nullptr) {
    widget = std::make_unique<desktop_cards::NotesCard>(
        drawn, *m_notes, desktop_cards::notesSettingsFrom(settings, desk::notes::defaultNotesFolder()),
        m_scriptDeps.configService
    );
  } else if (type == "photo") {
    widget = std::make_unique<desktop_cards::PhotoCard>(drawn, desktop_cards::photoSettingsFrom(settings), m_dirWatcher);
  } else if (type == "system" && m_sysmon != nullptr) {
    widget = std::make_unique<desktop_cards::SystemCard>(drawn, *m_sysmon);
  } else if (type == "month") {
    widget = std::make_unique<desktop_cards::MonthCard>(drawn);
  } else if (type == "nepali_calendar") {
    widget = std::make_unique<desktop_cards::MonthCard>(
        drawn, getStringSetting(settings, "script") == "latin" ? desktop_cards::MonthCalendar::NepaliLatin
                                                               : desktop_cards::MonthCalendar::Nepali
    );
  } else if (type == "countdown") {
    widget = std::make_unique<desktop_cards::CountdownCard>(drawn, desktop_cards::countdownSettingsFrom(settings));
  } else if (type == "todo" && m_notes != nullptr) {
    widget = std::make_unique<desktop_cards::NotesCard>(
        drawn, *m_notes, desktop_cards::taskSettingsFrom(settings), m_scriptDeps.configService
    );
  } else if (type == "phone" && m_link != nullptr) {
    widget = std::make_unique<desktop_cards::PhoneCard>(drawn, *m_link, m_phone, m_notifications);
  } else if (type == "recent_files") {
    widget = std::make_unique<desktop_cards::RecentCard>(
        drawn,
        desktop_cards::RecentCard::Services{
            .thumbnails = m_thumbnails, .dirs = m_dirWatcher, .screenshotFolder = m_screenshotFolder
        }
    );
  } else if (type == "world_clock") {
    widget = std::make_unique<desktop_cards::WorldClockCard>(
        drawn,
        std::array{
            getStringSetting(settings, "zone"), getStringSetting(settings, "zone_2", "Europe/London"),
            getStringSetting(settings, "zone_3", "America/New_York")
        },
        m_scriptDeps.configService
    );
  } else if (!desktop_widgets::drawsCard(type, settings)) {
    return nullptr;
  } else if (type == "volume" && m_pipewire != nullptr) {
    widget = std::make_unique<desktop_cards::VolumeCard>(
        drawn, *m_pipewire, m_scriptDeps.configService,
        desktop_cards::VolumeCard::Options{
            .input = getStringSetting(settings, "device", "output") == "input",
            .showDevice = getBoolSetting(settings, "show_device", true),
            .step = std::clamp(static_cast<float>(getIntSetting(settings, "scroll_step", 5)) / 100.0F, 0.01F, 0.25F),
        }
    );
  } else if (type == "button") {
    widget = std::make_unique<desktop_cards::ButtonCard>(
        size,
        desktop_cards::ButtonCardOptions{
            .glyph = getStringSetting(settings, "glyph"),
            .label = getStringSetting(settings, "label"),
            .command = getStringSetting(settings, "command"),
        }
    );
  } else if (type == "label") {
    widget = std::make_unique<desktop_cards::TextCard>(
        drawn,
        desktop_cards::TextCardOptions{
            .title = getStringSetting(settings, "title"), .text = getStringSetting(settings, "description")
        }
    );
  }
  if (widget != nullptr) {
    widget->setContentScale(contentScale);
  }
  if (auto* card = m_lock ? dynamic_cast<desktop_cards::WidgetCard*>(widget.get()) : nullptr; card != nullptr) {
    card->useOnLock();
  }
  return widget;
}

std::unique_ptr<DesktopWidget> DesktopWidgetFactory::create(
    const std::string& type, const std::unordered_map<std::string, WidgetSettingValue>& settings, float contentScale
) const {
  if (type == desktop_clock::kWordsType) {
    auto widget =
        std::make_unique<DesktopGlassClock>(desktop_clock::settingsFrom(type, settings), m_scriptDeps.configService);
    widget->setContentScale(contentScale);
    return widget;
  }
  if (type == "calendar") {
    auto widget = std::make_unique<DesktopCalendarWidget>(
        m_scriptDeps.configService, m_calendar, m_platform,
        DesktopCalendarWidget::Options{
            .showEvents = getBoolSetting(settings, "show_events", true),
            .showWeekNumbers = getBoolSetting(settings, "show_week_numbers", false),
        }
    );
    applyCommonSettings(*widget, settings);
    widget->setContentScale(contentScale);
    return widget;
  }

  if (type == "clock") {
    const std::string styleSetting = getStringSetting(settings, "clock_style", "digital");
    const DesktopClockWidget::Style style =
        styleSetting == "analog" ? DesktopClockWidget::Style::Analog : DesktopClockWidget::Style::Digital;
    auto widget = std::make_unique<DesktopClockWidget>(DesktopClockWidget::Options{
        .style = style,
        .format = getStringSetting(settings, "format", "{:%H:%M}"),
        .color = getColorSpecSetting(settings, "color", colorSpecFromRole(ColorRole::Label1)),
        .shadow = getBoolSetting(settings, "shadow", true),
        .showCircle = getBoolSetting(settings, "circle", true),
        .showSeconds = getBoolSetting(settings, "show_seconds", true),
        .centerText = getBoolSetting(settings, "center_text", true),
        .timezone = getStringSetting(settings, "timezone", ""),
    });
    applyCommonSettings(*widget, settings);
    widget->setContentScale(contentScale);
    return widget;
  }

  if (type == "audio_visualizer") {
    if (m_pipewireSpectrum == nullptr) {
      kLog.warn("desktop widget factory: audio_visualizer requires PipeWireSpectrum");
      return nullptr;
    }
    auto widget = std::make_unique<DesktopAudioVisualizerWidget>(
        m_pipewireSpectrum,
        DesktopAudioVisualizerWidget::Options{
            .bands = getIntSetting(settings, "bands", 32),
            .mirrored = getBoolSetting(settings, "mirrored", true),
            .reversed = getBoolSetting(settings, "reversed", false),
            .centered = getBoolSetting(settings, "centered", true),
            .wave = getBoolSetting(settings, "show_wave", false),
            .showWhenIdle = getBoolSetting(settings, "show_when_idle", true),
            .color1 = getColorSpecSetting(settings, "color_1", colorSpecFromRole(ColorRole::Accent)),
            .color2 = getColorSpecSetting(settings, "color_2", colorSpecFromRole(ColorRole::Accent)),
        }
    );
    applyCommonSettings(*widget, settings);
    widget->setContentScale(contentScale);
    return widget;
  }

  if (type == "fancy_audio_visualizer") {
    if (m_pipewireSpectrum == nullptr) {
      kLog.warn("desktop widget factory: fancy_audio_visualizer requires PipeWireSpectrum");
      return nullptr;
    }
    const auto mode = getFancyAudioVisualizerMode(settings);
    if (!mode.has_value()) {
      return nullptr;
    }
    auto widget = std::make_unique<DesktopFancyAudioVisualizerWidget>(
        m_pipewireSpectrum,
        DesktopFancyAudioVisualizerWidget::Options{
            .mode = *mode,
            .sensitivity = getFloatSetting(settings, "sensitivity", 1.5F),
            .rotationSpeed = getFloatSetting(settings, "rotation_speed", 0.5F),
            .barWidth = getFloatSetting(settings, "bar_width", 0.6F),
            .ringOpacity = getFloatSetting(settings, "ring_opacity", 0.8F),
            .bloomIntensity = getFloatSetting(settings, "bloom_intensity", 0.5F),
            .waveThickness = getFloatSetting(settings, "wave_thickness", 1.0F),
            .innerDiameter = getFloatSetting(settings, "inner_diameter", 0.7F),
            .fadeWhenIdle = getBoolSetting(settings, "fade_when_idle", true),
            .primaryColor = getColorSpecSetting(settings, "primary_color", colorSpecFromRole(ColorRole::Accent)),
            .secondaryColor = getColorSpecSetting(settings, "secondary_color", colorSpecFromRole(ColorRole::Accent)),
        }
    );
    applyCommonSettings(*widget, settings, false);
    widget->setContentScale(contentScale);
    return widget;
  }

  if (type == "sticker") {
    auto widget = std::make_unique<DesktopStickerWidget>(
        getStringSetting(settings, "image_path"), std::clamp(getFloatSetting(settings, "opacity", 1.0F), 0.0F, 1.0F)
    );
    applyCommonSettings(*widget, settings);
    widget->setContentScale(contentScale);
    return widget;
  }

  if (type == "weather") {
    if (m_weather == nullptr) {
      kLog.warn("desktop widget factory: weather requires WeatherService");
      return nullptr;
    }
    auto widget = std::make_unique<DesktopWeatherWidget>(
        m_weather,
        DesktopWeatherWidget::Options{
            .color = getColorSpecSetting(settings, "color", colorSpecFromRole(ColorRole::Label1)),
            .shadow = getBoolSetting(settings, "shadow", true),
            .showForecast = getBoolSetting(settings, "show_forecast", false),
            .forecastDays = getIntSetting(settings, "forecast_days", 3),
        }
    );
    applyCommonSettings(*widget, settings);
    widget->setContentScale(contentScale);
    return widget;
  }

  if (type == "media_player") {
    if (m_mpris == nullptr) {
      kLog.warn("desktop widget factory: media_player requires MprisService");
      return nullptr;
    }
    auto widget = std::make_unique<DesktopMediaPlayerWidget>(
        m_mpris, m_httpClient, m_pipewireSpectrum,
        DesktopMediaPlayerWidget::Options{
            .vertical = getStringSetting(settings, "layout", "horizontal") == "vertical",
            .color = getColorSpecSetting(settings, "color", colorSpecFromRole(ColorRole::Label1)),
            .shadow = getBoolSetting(settings, "shadow", true),
            .hideWhenNoMedia = getBoolSetting(settings, "hide_when_no_media", false),
            .albumArtBackground = getBoolSetting(settings, "album_art_background", false),
            .albumArtBlur = getIntSetting(settings, "album_art_blur", 24),
            .audioVisualizer = getBoolSetting(settings, "audio_visualizer", false),
        }
    );
    applyCommonSettings(*widget, settings);
    widget->setContentScale(contentScale);
    return widget;
  }

  if (type == "label") {
    auto widget = std::make_unique<DesktopLabelWidget>(DesktopLabelWidget::Options{
        .title = getStringSetting(settings, "title", "Title"),
        .description = getStringSetting(settings, "description"),
        .color = getColorSpecSetting(settings, "color", colorSpecFromRole(ColorRole::Label1)),
        .opacity = std::clamp(getFloatSetting(settings, "opacity", 1.0F), 0.0F, 1.0F),
        .shadow = getBoolSetting(settings, "shadow", true),
    });
    applyCommonSettings(*widget, settings);
    widget->setContentScale(contentScale);
    return widget;
  }

  if (type == "button") {
    auto widget = std::make_unique<DesktopButtonWidget>(DesktopButtonWidget::Options{
        .glyph = getStringSetting(settings, "glyph"),
        .label = getStringSetting(settings, "label"),
        .command = getStringSetting(settings, "command"),
        .variant = getButtonVariant(settings),
        .showBackground = getBoolSetting(settings, "background", true),
        .labelColor = getOptionalColorSpecSetting(settings, "color"),
        .hoverBackground = getColorSpecSetting(settings, "hover_background", colorSpecFromRole(ColorRole::Fill3)),
    });
    widget->setFontFamily(getStringSetting(settings, "font_family", ""));
    widget->setContentScale(contentScale);
    return widget;
  }

  if (type == "sysmon") {
    if (m_sysmon == nullptr) {
      kLog.warn("desktop widget factory: sysmon requires SystemMonitorService");
      return nullptr;
    }
    auto parseStat = [](const std::string& s) -> DesktopSysmonStat {
      if (s == "cpu_temp")
        return DesktopSysmonStat::CpuTemp;
      if (s == "cpu_freq")
        return DesktopSysmonStat::CpuFreq;
      if (s == "gpu_temp")
        return DesktopSysmonStat::GpuTemp;
      if (s == "gpu_usage")
        return DesktopSysmonStat::GpuUsage;
      if (s == "gpu_vram")
        return DesktopSysmonStat::GpuVram;
      if (s == "gpu_vram_used")
        return DesktopSysmonStat::GpuVramUsed;
      if (s == "ram_pct")
        return DesktopSysmonStat::RamPct;
      if (s == "swap_pct")
        return DesktopSysmonStat::SwapPct;
      if (s == "net_rx")
        return DesktopSysmonStat::NetRx;
      if (s == "net_tx")
        return DesktopSysmonStat::NetTx;
      return DesktopSysmonStat::CpuUsage;
    };
    const DesktopSysmonStat stat = parseStat(getStringSetting(settings, "stat", "cpu_usage"));
    const std::string displayStr = getStringSetting(settings, "display", "graph");
    const DesktopSysmonDisplayMode displayMode =
        displayStr == "gauge" ? DesktopSysmonDisplayMode::Gauge : DesktopSysmonDisplayMode::Graph;
    const std::string gaugeLayoutStr = getStringSetting(settings, "gauge_layout", "horizontal");
    const DesktopSysmonGaugeLayout gaugeLayout =
        gaugeLayoutStr == "vertical" ? DesktopSysmonGaugeLayout::Vertical : DesktopSysmonGaugeLayout::Horizontal;
    std::optional<DesktopSysmonStat> stat2;
    if (displayMode == DesktopSysmonDisplayMode::Graph) {
      const std::string stat2Str = getStringSetting(settings, "stat2");
      if (!stat2Str.empty()) {
        stat2 = parseStat(stat2Str);
      }
    }
    auto widget = std::make_unique<DesktopSysmonWidget>(
        m_sysmon,
        DesktopSysmonWidget::Options{
            .stat = stat,
            .stat2 = stat2,
            .displayMode = displayMode,
            .gaugeLayout = gaugeLayout,
            .lineColor = getColorSpecSetting(settings, "color", colorSpecFromRole(ColorRole::Accent)),
            .lineColor2 = getColorSpecSetting(settings, "color2", colorSpecFromRole(ColorRole::Accent)),
            .highlightColor = getColorSpecSetting(settings, "highlight_color", colorSpecFromRole(ColorRole::DangerText)),
            .networkInterface = getStringSetting(settings, "interface"),
            .networkSpeedUnit =
                FormatUnits::decimalByteRateUnitFromString(getStringSetting(settings, "network_speed_unit", "auto")),
            .networkSpeedLabelStyle = getBoolSetting(settings, "network_speed_compact", false)
                ? FormatUnits::ByteRateLabelStyle::Compact
                : FormatUnits::ByteRateLabelStyle::Full,
            .networkSpeedDecimalPlaces = std::clamp(
                getIntSetting(settings, "network_speed_decimal_places", 1),
                FormatUnits::kMinCompactByteRateDecimalPlaces, FormatUnits::kMaxCompactByteRateDecimalPlaces
            ),
            .showLabel = getBoolSetting(settings, "show_label", true),
            .labelMinWidth = getFloatSetting(settings, "label_min_width", 0.0F),
            .shadow = getBoolSetting(settings, "shadow", true),
        }
    );
    applyCommonSettings(*widget, settings);
    widget->setContentScale(contentScale);
    return widget;
  }

  if (type == "volume") {
    if (m_pipewire == nullptr) {
      kLog.warn("desktop widget factory: volume requires PipeWireService");
      return nullptr;
    }
    auto widget = std::make_unique<DesktopVolumeWidget>(
        m_pipewire,
        DesktopVolumeWidget::Options{
            .glyph = getStringSetting(settings, "glyph"),
            .fillColor = getColorSpecSetting(settings, "fill_color", colorSpecFromRole(ColorRole::Accent)),
            .trackColor = getColorSpecSetting(settings, "track_color", colorSpecFromRole(ColorRole::Label2)),
            .input = getStringSetting(settings, "device", "output") == "input",
            .showDevice = getBoolSetting(settings, "show_device", true),
            .shadow = getBoolSetting(settings, "shadow", true),
            .scrollStepPercent = getIntSetting(settings, "scroll_step", 5),
            .config = m_scriptDeps.configService,
        }
    );
    applyCommonSettings(*widget, settings);
    widget->setContentScale(contentScale);
    return widget;
  }

  if (type == "login_box") {
    auto widget = std::make_unique<DesktopLoginBoxWidget>();
    widget->setSettings(settings);
    widget->setContentScale(contentScale);
    return widget;
  }

  if (auto pluginEntry = scripting::PluginRegistry::instance().resolve(type);
      pluginEntry.has_value() && pluginEntry->entry->kind == scripting::PluginEntryKind::DesktopWidget) {
    if (m_scriptDeps.scriptApi == nullptr) {
      kLog.warn("desktop widget factory: plugin widget \"{}\" requires script support in this host", type);
      return nullptr;
    }
    auto seeded = scripting::seedEntrySettings(*pluginEntry->entry, settings);
    static const std::unordered_map<std::string, WidgetSettingValue> kNoPluginOverrides;
    const auto* pluginOverrides = &kNoPluginOverrides;
    const auto* allPluginSettings = m_scriptDeps.configService != nullptr
        ? &m_scriptDeps.configService->config().features.get<settings::PluginSettings>().byPlugin
        : m_scriptDeps.pluginSettings;
    if (allPluginSettings != nullptr) {
      const auto& pluginSettings = *allPluginSettings;
      if (const auto psIt = pluginSettings.find(pluginEntry->manifest->id); psIt != pluginSettings.end()) {
        pluginOverrides = &psIt->second;
      }
    }
    scripting::mergePluginSettings(*pluginEntry->manifest, *pluginOverrides, seeded);
    auto widget = std::make_unique<PluginDesktopWidget>(
        scripting::PluginRuntimeContext{
            .entryId = pluginEntry->fullId(),
            .sourcePath = pluginEntry->sourcePath,
            .pluginDir = pluginEntry->pluginDir,
            .settings = std::move(seeded),
            .scriptApi = *m_scriptDeps.scriptApi,
            .fileWatcher = m_scriptDeps.fileWatcher,
            .httpClient = m_httpClient,
            .clipboard = m_scriptDeps.clipboard,
        },
        std::string{}
    );
    applyCommonSettings(*widget, settings);
    widget->setContentScale(contentScale);
    return widget;
  }

  kLog.warn("desktop widget factory: unknown widget type \"{}\"", type);
  return nullptr;
}
