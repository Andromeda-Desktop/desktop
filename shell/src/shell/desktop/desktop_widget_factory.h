#pragma once

#include "shell/desktop/desktop_widget.h"
#include "shell/desktop/desktop_widget_services.h"
#include "shell/desktop/widget_grid.h"

#include <memory>
#include <string>
#include <unordered_map>

class HttpClient;
class LocationService;
class CalendarService;
class CompositorPlatform;
class DirectoryWatcher;
class FocusTimer;
class MprisService;
class NotesService;
class SystemMonitorService;
class PipeWireService;
class PipeWireSpectrum;
class WeatherService;

class DesktopWidgetFactory {
public:
  explicit DesktopWidgetFactory(DesktopWidgetRuntimeServices services);

  [[nodiscard]] std::unique_ptr<DesktopWidget> create(
      const std::string& type, const std::unordered_map<std::string, WidgetSettingValue>& settings,
      float contentScale = 1.0F
  ) const;
  // The desktop's card for a type the new set draws; null for every other type, which create() makes.
  [[nodiscard]] std::unique_ptr<DesktopWidget> createCard(
      const std::string& type, const std::unordered_map<std::string, WidgetSettingValue>& settings, float contentScale,
      desktop_widgets::GridSpan size
  ) const;

private:
  CalendarService* m_calendar = nullptr;
  CompositorPlatform* m_platform = nullptr;
  PipeWireService* m_pipewire = nullptr;
  PipeWireSpectrum* m_pipewireSpectrum = nullptr;
  const WeatherService* m_weather = nullptr;
  const LocationService* m_location = nullptr;
  MprisService* m_mpris = nullptr;
  HttpClient* m_httpClient = nullptr;
  SystemMonitorService* m_sysmon = nullptr;
  UPowerService* m_upower = nullptr;
  const LinkPhoneState* m_link = nullptr;
  FocusTimer* m_focusTimer = nullptr;
  const ShortcutServices* m_shortcuts = nullptr;
  DirectoryWatcher* m_dirWatcher = nullptr;
  NotesService* m_notes = nullptr;
  DesktopWidgetScriptDeps m_scriptDeps;
};
