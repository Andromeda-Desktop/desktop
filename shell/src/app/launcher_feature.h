#pragma once

#include <functional>
#include <memory>
#include <string>

class AccountsService;
class AppMenuRegistrar;
class AsyncTextureCache;
class BrightnessService;
class CalculatorService;
class ClipboardProvider;
class ClipboardService;
class CompositorPlatform;
class ConfigService;
class CountdownService;
class DesktopIcons;
class FilesProvider;
class HttpClient;
class IpcService;
class Launcher;
class LinkService;
class LiveAppearanceSync;
class NotificationManager;
class PanelManager;
class PeopleService;
class PipeWireService;
class SessionActionRunner;
class SessionBus;
class SettingsProvider;
class SettingsWindow;
class ShellWaylandConnection;
class StoreProvider;
class ThumbnailService;
class ToastOverlay;
struct ShortcutServices;
namespace noctalia::theme {
  class ThemeService;
}

// What the launcher's providers read and do. Everything referred to outlives the launcher.
struct LauncherServices {
  ConfigService& config;
  PanelManager& panels;
  CompositorPlatform& platform;
  ShellWaylandConnection& wayland;
  noctalia::theme::ThemeService& theme;
  LiveAppearanceSync& liveAppearance;
  SettingsWindow& settingsWindow;
  IpcService& ipc;
  SessionActionRunner& session;
  NotificationManager& notifications;
  ToastOverlay& toast;
  DesktopIcons& desktopIcons;
  ClipboardService& clipboard;
  CountdownService& timers;
  CalculatorService& calculator;
  HttpClient& http;
  ThumbnailService& thumbnails;
  AsyncTextureCache& textures;
  AccountsService* accounts;
  SessionBus* bus; // null without a session bus
  // Each returns null while its service is not there.
  std::function<AppMenuRegistrar*()> appMenus;
  std::function<BrightnessService*()> brightness;
  std::function<PipeWireService*()> pipewire;
  std::function<PeopleService*()> people;
  std::function<LinkService*()> link;
  std::function<void(const std::string& login, const std::string& name)> switchUser;
  // An app install started, moved on or ended.
  std::function<void()> installProgress;
  // The launcher closed on a copied entry, which goes to the window behind it.
  std::function<void(bool isImage)> pasteCopied;
};

struct LauncherFeature {
  std::unique_ptr<Launcher> panel;
  // Of the panel.
  FilesProvider* files = nullptr;
  ClipboardProvider* clipboard = nullptr;
  SettingsProvider* settings = nullptr;
  StoreProvider* store = nullptr; // null without a session bus
};

// The launcher with its built-in providers. `shortcuts` is read only during the call.
[[nodiscard]] LauncherFeature makeLauncher(const LauncherServices& services, const ShortcutServices& shortcuts);
