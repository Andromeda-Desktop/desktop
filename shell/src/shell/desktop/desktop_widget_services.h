#pragma once

#include "config/widget_setting_value.h"

#include <functional>
#include <string>
#include <unordered_map>

class ClipboardService;
class CalendarService;
class CompositorPlatform;
class ConfigService;
class DirectoryWatcher;
class FileWatcher;
class FocusTimer;
class HttpClient;
class LinkPhoneState;
class LockCalendarClient;
class LinkService;
class LocationService;
class MprisService;
class NotesService;
class NotificationManager;
class PipeWireService;
class PipeWireSpectrum;
class RenderContext;
class SharedTextureCache;
struct ShortcutServices;
class ShownWallpapers;
class SystemMonitorService;
class ThumbnailService;
class UPowerService;
class WaylandConnection;
class WeatherService;
struct KeyboardEvent;
struct wl_surface;

// Takes a key for one of the desktop widget surfaces; false when the surface is none of them. The host that owns the
// surfaces sets it.
using DesktopWidgetKeys = std::function<bool(wl_surface*, const KeyboardEvent&)>;

namespace scripting {
  class ScriptApiContext;
}

// Dependencies for plugin-backed (`[[desktop_widget]]`) widgets. All-null means
// plugin desktop widgets are unavailable in this factory (e.g. tests).
struct DesktopWidgetScriptDeps {
  scripting::ScriptApiContext* scriptApi = nullptr;
  FileWatcher* fileWatcher = nullptr;
  ClipboardService* clipboard = nullptr;
  ConfigService* configService = nullptr;
  // Plugin-level settings by plugin id, for hosts without a ConfigService (the lock helper).
  const std::unordered_map<std::string, std::unordered_map<std::string, WidgetSettingValue>>* pluginSettings = nullptr;
};


struct DesktopWidgetRuntimeServices {
  // The widgets stand on a lock screen: a private one shows nothing until the user allows it (desktop_edit::hiddenOnLock),
  // and a press opens nothing (WidgetCard::useOnLock).
  bool lock = false;
  CalendarService* calendar = nullptr;
  // The events for a process without `calendar`.
  LockCalendarClient* lockCalendar = nullptr;
  CompositorPlatform* platform = nullptr;
  PipeWireService* pipewire = nullptr;
  PipeWireSpectrum* pipewireSpectrum = nullptr;
  const WeatherService* weather = nullptr;
  const LocationService* location = nullptr;
  MprisService* mpris = nullptr;
  HttpClient* httpClient = nullptr;
  SystemMonitorService* sysmon = nullptr;
  UPowerService* upower = nullptr;
  // The connected phone, for its battery.
  const LinkPhoneState* link = nullptr;
  FocusTimer* focusTimer = nullptr;
  // What the quick buttons act on; only the desktop sets it, so no lock screen can switch anything.
  const ShortcutServices* shortcuts = nullptr;
  DirectoryWatcher* dirWatcher = nullptr;
  NotesService* notes = nullptr;
  // Only the desktop sets these three. Without them the phone card has its battery and how many notifications it holds
  // (`link`), and files have the icon of their kind.
  LinkService* phone = nullptr;
  NotificationManager* notifications = nullptr;
  ThumbnailService* thumbnails = nullptr;
  // Where the user has screenshots go, as set; empty for the usual folder.
  std::function<std::string()> screenshotFolder;
  DesktopWidgetScriptDeps scriptDeps;
};

struct DesktopWidgetServices {
  WaylandConnection& wayland;
  ConfigService* config = nullptr;
  RenderContext* renderContext = nullptr;
  DesktopWidgetRuntimeServices runtime;
  SharedTextureCache* textureCache = nullptr;
  DesktopWidgetKeys* keys = nullptr;
  // The desktop wallpaper's place on each output, for a clock drawn over it.
  ShownWallpapers* wallpaper = nullptr;
};
