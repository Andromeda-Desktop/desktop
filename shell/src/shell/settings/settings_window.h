#pragma once

#include "compositors/mirror_control.h"
#include "compositors/output_management.h"
#include "compositors/settings_control.h"
#include "core/files/file_watcher.h"
#include "core/files/wallpaper_scanner.h"
#include "core/latest_request.h"
#include "core/requested.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "dbus/bluetooth/bluetooth_search.h"
#include "dbus/locale/locale_service.h"
#include "dbus/network/wifi_search.h"
#include "dbus/sensor/ambient_light_service.h"
#include "dbus/timedate/timedate_service.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "scripting/plugin_file_cache.h"
#include "scripting/plugin_manager.h"
#include "scripting/plugins_config.h"
#include "shell/control_center/detail/detail_page.h"
#include "shell/network/enterprise_sign_in.h"
#include "shell/settings/biometric_enroll_sheet.h"
#include "shell/settings/config_export_dialog_modal.h"
#include "shell/settings/display_undo.h"
#include "shell/settings/settings_bar_picture.h"
#include "shell/settings/settings_color_profiles.h"
#include "shell/settings/settings_content_about.h"
#include "shell/settings/settings_content_agents.h"
#include "shell/settings/settings_content_bluetooth.h"
#include "shell/settings/settings_content_displays.h"
#include "shell/settings/settings_content_dock.h"
#include "shell/settings/settings_content_privacy.h"
#include "shell/settings/settings_content_problems.h"
#include "shell/settings/settings_content_shortcuts.h"
#include "shell/settings/settings_content_sound.h"
#include "shell/settings/settings_content_users.h"
#include "shell/settings/settings_content_wallpaper.h"
#include "shell/settings/settings_content_wifi.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_modal_host.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/settings_sheet_modal.h"
#include "shell/settings/speaker_sound.h"
#include "shell/settings/widget_add_popup.h"
#include "shell/settings/wifi_join_form.h"
#include "system/app_permissions.h"
#include "system/xkb_layout_catalog.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/controls/roving_list_nav.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/select_dropdown_popup.h"
#include "ui/dialogs/layer_popup_host.h"
#include "ui/dialogs/search_picker_popup.h"
#include "wallpaper/wallpaper_selection.h"
#include "wayland/toplevel_surface.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <sdbus-c++/IProxy.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class AppPermissions;
class BiometricEnrollment;
class BluetoothAgent;
class SessionBus;
class Box;
class EasyEffectsService;
class BluetoothService;
class ProxyService;
class AgentsModel;
class AndroidModel;
class PrintersModel;
class MprisService;
class BrightnessService;
class PipeWireService;
namespace picture_text {
  class Client;
}
template <typename Client> class ModelList;
class SpeechModels;
class Slider;
class INetworkService;
class NmHotspot;
class AsyncTextureCache;
class Button;
class AccountsService;
class PowerProfilesService;
class PowerConfigService;
class SystemHealthService;
class SoftwareUpdateService;
class ActivityMonitor;
class ActivityDetails;
class ScreenTimeService;
class CalendarService;
class ClipboardService;
class NotificationManager;
class LinkService;
class LocationService;
class IpcService;
class ConfigService;
class CompositorPlatform;
class ColorPickerDialogPresenter;
class DependencyService;
class FileDialogPresenter;
class Flex;
class GlyphPickerDialogPresenter;
class IdleInhibitor;
class Input;
class Label;
class RenderContext;
class SystemBus;
class ThumbnailService;
class UPowerService;
class WindowRulesService;
class ShellWaylandConnection;
struct zwp_keyboard_shortcuts_inhibitor_v1;
struct KeyboardEvent;
struct PointerEvent;
struct wl_output;
struct wl_surface;

namespace noctalia::theme {
  class ThemeService;
} // namespace noctalia::theme

namespace setup {
  class Folder;
  class Steps;
}

namespace settings {
  class ProxyPage;
  class VpnPage;
  class SettingsDialogPresenter;
  struct SettingsAndroidContext;
  struct SettingsContentContext;
  struct SettingsBarManagementContext;
  struct SettingsPage;
  struct SettingsPart;
  class SetupController;
  class SpeakerTuning;
} // namespace settings

// Standalone xdg-toplevel settings UI (same binary as the shell; shares RenderContext).
class SettingsWindow {
public:
  SettingsWindow();
  ~SettingsWindow();

  void initialize(
      ShellWaylandConnection& wayland, ConfigService* config, RenderContext* renderContext, DependencyService* dependencies,
      UPowerService* upower, CompositorPlatform* platform, AccountsService* accounts = nullptr
  );

  // A token from the user's own click or key press brings an open window forward (un-minimized, on its workspace). Without
  // one an open window only routes to the page and stays where it is.
  void open(std::string context = "", const std::string& activationToken = {});
  void toggle(std::string context, wl_output* output, const std::string& activationToken = {});
  void openToBarWidget(std::string barName, std::string widgetName);
  // Opens the window on the plugins section with the plugin's settings editor.
  // Returns false when the plugin is unknown, disabled, or exposes no settings.
  [[nodiscard]] bool openToPlugin(std::string pluginId);
  void close();
  // Closes the window for a widget editor while preserving the active section for its return.
  void closeForWidgetEditor();
  // Reopens the section saved by closeForWidgetEditor(), if any.
  void reopenAfterWidgetEditor();
  [[nodiscard]] bool isOpen() const noexcept { return m_surface != nullptr && m_surface->isRunning(); }
  [[nodiscard]] wl_surface* wlSurface() const noexcept {
    return m_surface != nullptr ? m_surface->wlSurface() : nullptr;
  }
  // A shortcut may only present the live window. It must never deep-link, close, or discard an edit.
  [[nodiscard]] wl_surface* shortcutSurface() const {
    return isOpen() && !hasPendingInteraction() ? wlSurface() : nullptr;
  }
  [[nodiscard]] bool ownsKeyboardSurface(wl_surface* surface) const noexcept;
  [[nodiscard]] std::optional<LayerPopupParentContext> popupParentContextForSurface(Surface* surface) const;
  [[nodiscard]] std::optional<LayerPopupParentContext> fallbackPopupParentContext() const;

  [[nodiscard]] bool onPointerEvent(const PointerEvent& event);
  void onKeyboardEvent(const KeyboardEvent& event);
  void onThemeChanged();
  // Title bar button side or style changed (Style::windowButtonsLeft, windowButtonStyle): the header rebuilds them.
  void onWindowButtonsChanged();
  // Settings › Glass or Reduce Transparency changed: the window glass follows at once.
  void onGlassChanged();
  void onFontChanged();
  void requestRedraw();
  void onExternalOptionsChanged();
  // A setting changed anywhere: the open page shows the new value.
  void onConfigReloaded();
  // The notification service changed: an open Notifications page follows a Focus changed elsewhere.
  void onNotificationStateChanged();
  void onPluginsChanged();
  // Shows what the plugin asks for, with Allow; false when the window is closed.
  bool askPluginPermissions(const scripting::PluginManifest& manifest);
  // Drop cached plugin-store files for a source that just advanced its git revision.
  void invalidatePluginSourceCache(const std::string& sourceName);
  void setOpenDesktopWidgetEditor(std::function<void()> callback) { m_openDesktopWidgetEditor = std::move(callback); }
  void setOpenLockscreenWidgetEditor(std::function<void()> callback) {
    m_openLockscreenWidgetEditor = std::move(callback);
  }
  void setOpenWallpaperPanel(std::function<void()> callback) { m_openWallpaperPanel = std::move(callback); }
  void setOpenLockWallpaper(std::function<void()> callback) { m_openLockWallpaper = std::move(callback); }
  // The window is gone for good; a hand-off to the widget editor does not count.
  void setOnClosed(std::function<void()> callback) { m_onClosed = std::move(callback); }
  // For the picture picker on the Wallpaper page.
  void setWallpaperSources(ThumbnailService* thumbnails, const noctalia::theme::ThemeService* theme) {
    m_thumbnails = thumbnails;
    m_themeService = theme;
  }
  void setPluginManager(scripting::PluginManager* manager) { m_pluginManager = manager; }
  void setSyncGreeterAppearance(std::function<void()> callback, std::function<bool()> available) {
    m_syncGreeterAppearance = std::move(callback);
    m_greeterSyncAvailable = std::move(available);
  }
  // The From Wallpaper accent ("#rrggbb"), or empty before it is picked.
  void setWallpaperAccent(std::function<std::string()> provider) { m_wallpaperAccent = std::move(provider); }
  // The theme's and the custom accent ("#rrggbb", empty when unknown) for the scheme: light when true.
  struct AccentChoices {
    std::string theme;
    std::string custom;
  };
  void setAccentChoices(std::function<AccentChoices(bool light)> provider) { m_accentChoices = std::move(provider); }
  // A frame limit changed on the Games page.
  void setGameLimitsChanged(std::function<void()> callback) { m_gameLimitsChanged = std::move(callback); }
  // The open game's title and the frame limit it is held to now; nothing without one.
  void setGameLimitHeld(std::function<std::optional<std::pair<std::string, double>>()> provider) {
    m_gameLimitHeld = std::move(provider);
  }
  void setResetLauncherUsage(std::function<void()> callback) { m_resetLauncherUsage = std::move(callback); }
  void setResetScreenTime(std::function<void()> callback) { m_resetScreenTime = std::move(callback); }
  void setOpenScreenTime(std::function<void()> callback) { m_openScreenTime = std::move(callback); }
  void setLocationProvider(std::function<const LocationService*()> location) {
    m_locationProvider = std::move(location);
  }
  void onLocationChanged();
  void setResetEncryptedStorage(std::function<void()> callback) { m_resetEncryptedStorage = std::move(callback); }
  // Also rebuilds the calendar account rows when an account's sync failure changes.
  void setCalendarService(CalendarService* service);
  void setSystemBus(SystemBus* bus) { m_systemBus = bus; }
  void setSetupFolder(setup::Folder& folder) { m_setupFolder = &folder; }
  void setSetupSteps(setup::Steps& steps) { m_setupSteps = &steps; }
  // Your Setup is what the window shows.
  [[nodiscard]] bool showsSetupSteps() const noexcept {
    return isOpen() && settings::settingsPageHasPart(m_selectedSection, "your-setup") && m_searchQuery.empty();
  }
  void onSetupStepsChanged();
  // The question whether the applied setup stays has been answered.
  void onSetupAnswered(bool kept);
  void setSessionBus(SessionBus* bus) { m_sessionBus = bus; }
  // Services start after Settings exists, so the pages ask for them when they build.
  void setConnectivityProviders(std::function<INetworkService*()> network, std::function<BluetoothService*()> bluetooth) {
    m_networkProvider = std::move(network);
    m_bluetoothProvider = std::move(bluetooth);
  }
  void setHotspotProvider(std::function<NmHotspot*()> hotspot) { m_hotspotProvider = std::move(hotspot); }
  void setProxyProvider(std::function<ProxyService*()> proxy) { m_proxyProvider = std::move(proxy); }
  // The proxy service's state changed, or it came or left.
  void onProxyChanged();
  void setBluetoothAgentProvider(std::function<BluetoothAgent*()> agent) { m_bluetoothAgentProvider = std::move(agent); }
  // EasyEffects profiles (null without it) and a short sound on the output in use, for the Sound page.
  void setSoundExtras(std::function<EasyEffectsService*()> effects, std::function<void()> testSound) {
    m_effectsProvider = std::move(effects);
    m_testSound = std::move(testSound);
  }
  // Wallpaper, focus or anything else the first screen names changed.
  void onHomeValuesChanged();
  // What the Agents page shows; `make` takes what draws the page anew and what updates the agent at work in it.
  void setAgents(
      const std::function<std::unique_ptr<AgentsModel>(std::function<void()> changed, std::function<void()> ticked)>& make
  );
  void onAgentsChanged();
  // Rebuilds an open Wi-Fi, Bluetooth or Network page; skipped while a password field is open.
  void onConnectivityChanged();
  void setBrightnessProvider(std::function<BrightnessService*()> brightness) {
    m_brightnessProvider = std::move(brightness);
  }
  void setAudioProvider(std::function<PipeWireService*()> audio) { m_audioProvider = std::move(audio); }
  void setSpeechModels(std::function<SpeechModels*()> models) { m_speechModels = std::move(models); }
  void setPictureTextModels(std::function<ModelList<picture_text::Client>*()> models) {
    m_pictureTextModels = std::move(models);
  }
  // Rebuilds an open page that lists downloadable models.
  void onModelsChanged();
  void setMprisProvider(std::function<MprisService*()> mpris) { m_mprisProvider = std::move(mpris); }
  void setLinkProvider(std::function<LinkService*()> link) { m_linkProvider = std::move(link); }
  // Rebuilds an open Phone and printers page, and tells the Android apps page.
  void onPhonesChanged();
  // One alert when the phone and an Android app here both have one.
  void setOneAlertSwitch(std::function<void(bool)> set) { m_setOneAlert = std::move(set); }
  void setPowerProfilesProvider(std::function<PowerProfilesService*()> profiles) {
    m_powerProfilesProvider = std::move(profiles);
  }
  void setPowerConfigProvider(std::function<PowerConfigService*()> config) { m_powerConfigProvider = std::move(config); }
  void setIdleInhibitor(IdleInhibitor* inhibitor) { m_idleInhibitor = inhibitor; }
  // For the apps' own rules on the Windows page; null where the compositor has none to change.
  void setWindowRules(WindowRulesService* rules);
  // The Sound page's speakers; `tuning` outlives the window.
  void setSpeakerTuning(settings::SpeakerTuning* tuning);
  // Battery page Apps card: the Activity monitor (created on demand), its details, screen time, and opening Activity.
  void setBatteryAppsSources(std::function<ActivityMonitor*()> activity, const ActivityDetails* details,
                             ScreenTimeService* screenTime, std::function<void(const std::string&)> openActivity) {
    m_activityProvider = std::move(activity);
    m_activityDetails = details;
    m_screenTime = screenTime;
    m_openActivityApp = std::move(openActivity);
  }
  void setSystemHealthProvider(std::function<SystemHealthService*()> health) { m_systemHealthProvider = std::move(health); }
  // Software Update page: the update client, failed user hooks (event, script), and the session restart.
  void setSoftwareUpdateSources(std::function<SoftwareUpdateService*()> service,
                                std::function<std::vector<std::pair<std::string, std::string>>()> hookFailures,
                                std::function<void()> restart) {
    m_softwareUpdateProvider = std::move(service);
    m_hookFailuresProvider = std::move(hookFailures);
    m_restartSession = std::move(restart);
  }
  // The update client changed: an open Software Update page rebuilds.
  void onSoftwareUpdateChanged();
  // Battery level, charge limit or power mode changed: the Battery and Power page shows them.
  void onPowerChanged();
  // Rebuilds an open Sound page when devices, defaults or mute change; volume steps do not rebuild.
  void onAudioChanged();
  void onBrightnessChanged();
  void setFileWatcher(FileWatcher* watcher) { m_fileWatcher = watcher; }
  // Source for the bar widget gesture action picker.
  void setIpcService(IpcService* service) { m_ipcService = service; }
  void setActivity(std::function<std::optional<std::size_t>()> flaggedCount, std::function<void()> open) {
    m_activityFlaggedCount = std::move(flaggedCount);
    m_openActivity = std::move(open);
  }
  void setNotificationManager(NotificationManager* manager) { m_notificationManager = manager; }
  void setClipboardService(ClipboardService* service) { m_clipboardService = service; }
  // Backs plugin-store thumbnails; trimmed when the window closes.
  void setAsyncTextureCache(AsyncTextureCache* cache) { m_asyncTextures = cache; }
  void initializeDialogPresenter(
      ColorPickerDialogPresenter& colorFallback, GlyphPickerDialogPresenter& glyphFallback,
      FileDialogPresenter& fileFallback, ThumbnailService& thumbnails
  );
  void shutdownDialogPresenter();
  [[nodiscard]] ColorPickerDialogPresenter* colorPickerDialogPresenter() noexcept;
  [[nodiscard]] GlyphPickerDialogPresenter* glyphPickerDialogPresenter() noexcept;
  [[nodiscard]] FileDialogPresenter* fileDialogPresenter() noexcept;

  void markSettingsWriteSuccess(bool requestRebuild = true);
  void markSettingsWriteError(std::string message);
  void warnOnUnusableSchedule(const std::vector<std::string>& path);
  void showTransientStatus(std::string message, bool isError = false);
  // What this machine offers to the settings registry; compositor pages only while the window holds their binding.
  [[nodiscard]] settings::RegistryEnvironment buildRegistryEnvironment(bool triggerWallpaperAccent = true) const;

private:
  // One visited page in the back/forward history.
  struct NavEntry {
    std::string page;
    std::string bar;
    std::string monitor;
    // A detail page inside the page, "kind:name" (a Wi-Fi network, a Bluetooth device); empty for the page itself.
    std::string detail;
    bool operator==(const NavEntry&) const = default;
  };
  struct NavStep {
    NavEntry entry;
    // Where the page was scrolled when the user left it; going back returns there.
    float scroll = 0.0F;
  };
  void destroyWindow();
  void openBrowserUrl(std::string url);
  [[nodiscard]] bool shouldUseModalDialogs() const noexcept;
  [[nodiscard]] bool hasPendingInteraction() const;
  void prepareFrame(bool needsUpdate, bool needsLayout);
  void buildScene(std::uint32_t width, std::uint32_t height);
  void rebuildSettingsContent();
  // Lets go of what only a part of another page needs: services, watches, half-typed passwords.
  void releaseHiddenParts();
  [[nodiscard]] bool pageHasPart(std::string_view part) const;
  [[nodiscard]] bool partVisible(const settings::SettingsPart& part) const;
  [[nodiscard]] std::vector<settings::SelectOption> availableOutputs() const;
  void refreshSettingsRegistry(const Config& cfg);
  void syncSelectedBarState(const Config& cfg, const std::vector<std::string>& availableBars);
  [[nodiscard]] std::unique_ptr<Flex> buildSearchField(float scale, float height);
  [[nodiscard]] std::unique_ptr<Flex> buildHeaderRow(float scale);
  [[nodiscard]] std::unique_ptr<Flex> buildStatusRow(float scale);
  [[nodiscard]] std::unique_ptr<Flex> buildBody(float scale);
  // Every name in the sidebar shows, also in a short window.
  void fitSidebar(float windowHeight);
  // The list of every page with what it is set to now, in a window with no sidebar.
  void addHomeContent(float scale);
  // The page Settings opens on: the one that was open last.
  [[nodiscard]] std::string lastPage() const;
  void keepLastPage();
  // Beside the sidebar the list of pages gives way to a page.
  void leaveHomeForPage();
  [[nodiscard]] std::string homeValue(std::string_view page) const;
  // The state of a place with one obvious switch.
  [[nodiscard]] std::optional<bool> homeSwitch(std::string_view page) const;
  void setHomeSwitch(std::string_view page, bool on);
  void forgetHome();
  // The value the row at `path` shows, as text.
  [[nodiscard]] std::string shownSetting(const std::vector<std::string>& path) const;
  // The page stands in its box: neither the first screen nor a search started there.
  [[nodiscard]] bool pageInBox() const;
  [[nodiscard]] bool sidebarShown() const;
  [[nodiscard]] std::string pageBadge(const settings::SettingsPage& page) const;
  void scrollSidebarTo(const Node* node);
  // The switch of a page that is one thing, which stands beside its name.
  struct PageSwitch {
    std::string name;
    bool on = false;
    std::function<void(bool)> set;
  };
  [[nodiscard]] std::optional<PageSwitch> pageSwitch();
  void addPageTitle(float scale);
  void addLockContent(const std::function<settings::SettingsContentContext()>& contentContext);
  void addBarContent(
      const std::function<settings::SettingsContentContext()>& contentContext,
      settings::SettingsBarManagementContext management
  );
  void addDockContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  void addAppearanceContent(const std::function<settings::SettingsContentContext()>& contentContext);
  // The rows of the part being built that show now.
  [[nodiscard]] std::vector<const settings::SettingEntry*> shownRows() const;
  // The desktop's wallpaper file for a page's small pictures, empty for a plain color.
  [[nodiscard]] std::string pictureWallpaper() const;
  // The heading of a part on a page with several.
  void addPartHeading(const settings::SettingsPart& part, float scale);
  // The open page's name, or its detail's.
  [[nodiscard]] std::string pageTitle() const;
  // The page the sidebar shows as open: a subpage's parent, else the page itself.
  [[nodiscard]] std::string sidebarPageId() const;
  [[nodiscard]] std::string resetPageScope() const;
  // The page's last row: puts its settings back, after a second press.
  void addResetPageRow(float scale);
  [[nodiscard]] std::unique_ptr<Flex> resetPageControl(float scale);
  void addSupportContent(float scale);
  void loadCrashRecords();
  [[nodiscard]] bool changedInThisWindow() const;
  // From search to the page, from a detail to its page, from a page to the first screen.
  void goBack();
  // Shows the search field with the keyboard in it.
  void openSearch(std::string text);
  void openNeighbourPage(int delta);
  void scrollNodeToView(const Node& node);
  [[nodiscard]] std::vector<settings::SelectOption> batteryDeviceOptions() const;
  // Bindable IPC commands, for the bar widget gesture action picker.
  [[nodiscard]] std::vector<settings::GestureActionOption> gestureActionCatalog() const;
  [[nodiscard]] settings::SettingsContentContext makeContentContext(
      const Config& cfg, const BarConfig* selectedBar, const BarMonitorOverride* selectedMonitorOverride
  );
  [[nodiscard]] std::vector<std::vector<std::string>> currentPageResetPaths() const;
  [[nodiscard]] bool
  tryPatchSettingsRegistryValue(const std::vector<std::string>& path, const ConfigOverrideValue& value);
  [[nodiscard]] bool tryPatchSettingsRegistryOverrides(
      const std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& overrides
  );
  [[nodiscard]] bool tryPatchSettingsRegistryResetValues(const std::vector<std::vector<std::string>>& paths);
  void rebuildFilterRow(float scale);
  void applyNavEntry(const NavEntry& entry);
  void navigateTo(
      std::string page, std::string bar = {}, std::string highlight = {}, std::string monitor = {}
  );
  void navigateHistory(int delta);
  // From a detail to its page; false on a page itself.
  bool navigateUp();
  void keepNavScroll();
  void openSearchResult(const settings::SettingEntry& entry);
  void openPlace(const settings::SettingsPlace& place);
  // Enter in the search field: the first result's page.
  void openFirstSearchResult();
  // Marks and scrolls to the hand-drawn row that m_highlightKey names, once its page has drawn it.
  void highlightPlace(const settings::SettingsContentContext& ctx);
  void requestSceneRebuild();
  void requestResetPageConfirmation();
  // Sends a compositor-owned path to the compositor's settings manager; false for a shell path. Empty clears it.
  bool commitCompositorSetting(const std::vector<std::string>& path, const std::string& value);
  void
  requestContentRebuild(bool refreshRegistry = false, bool refreshFilterRow = false, bool rebuildEditorSheet = false);
  void scheduleDeferredRebuild();
  void markPluginListDirty();
  void refreshPluginListIfNeeded();
  void loadBackgroundGrants();
  [[nodiscard]] int backgroundAppCount() const;
  void addDisplaysContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  [[nodiscard]] bool hasPendingDisplayEdits() const;
  void onDisplaysChanged();
  void addInputContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  void addShortcutsContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  // Binds the compositor's settings manager for as long as Settings is open; a no-op when it is not advertised.
  void ensureCompositorSettings();
  void setCompositorSetting(const std::string& key, const std::string& value);
  // One compositor change: one reload, one batch for subscribers.
  void setCompositorSettings(const std::vector<std::pair<std::string, std::string>>& writes);
  void addDateTimeContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  void onDateTimeChanged();
  void addLanguageContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  void onLanguageChanged();
  void addDefaultAppsContent(float scale);
  void addDevicesContent(float scale);
  void addNotificationsContent(const std::function<settings::SettingsContentContext()>& contentContext);
  void addScreenshotContent(const std::function<settings::SettingsContentContext()>& contentContext);
  void addAccessibilityContent(const std::function<settings::SettingsContentContext()>& contentContext);
  void addWindowsContent(const std::function<settings::SettingsContentContext()>& contentContext);
  void addDesktopLayoutContent(const std::function<settings::SettingsContentContext()>& contentContext);
  // Asks the compositor which outputs there are and what each can do, once.
  void bindDisplays();
  void addGamesContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  void addLauncherContent(const std::function<settings::SettingsContentContext()>& contentContext);
  void addWallpaperContent(const std::function<settings::SettingsContentContext()>& contentContext);
  void addProblemsContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  void addChangesContent(float scale);
  // Take changes of the journal back; false when one no longer fits, with the reason shown.
  bool undoChange(std::size_t index);
  void undoLastChange();
  void redoChange();
  // Finishes an undo or a redo: sends the compositor its part; false, with the reason shown, for a refused one.
  bool finishJournalStep(const std::optional<std::vector<std::pair<std::string, std::string>>>& compositorWrites);
  void addSetupContent(float scale);
  void addSoftwareUpdateContent(float scale);
  void addWifiContent(float scale);
  [[nodiscard]] network_sign_in::EnterpriseSignIn& signInFor(INetworkService* network);
  void closeSignIn();
  // Draws `m_hosted` for the view m_detail; the page is made by `make` when the view is new.
  void addHostedContent(float scale, const std::function<std::unique_ptr<control_center::DetailPage>()>& make);
  // Before the content goes: the hosted page keeps its state only while its view stays.
  void releaseHostedContent(bool viewStays);
  void openSignInPage();
  void addBluetoothContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  // Tells the owners of a pairing question and a Wi-Fi join whether the page that shows them is on screen.
  void syncPageHolds();
  void addNetworkContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  [[nodiscard]] settings::VpnPage& vpnPage();
  [[nodiscard]] settings::ProxyPage& proxyPage();
  void updateProxyPage();
  void attachDropTarget();
  [[nodiscard]] bool takesVpnDrop() const;
  void setVpnDropping(bool dropping);
  void addPrintersContent(float scale);
  // Android apps: the line on Apps and tools, and the pages it opens. The model is made with the first of them.
  AndroidModel& androidModel();
  void openAndroid(std::string_view package);
  void nameAndroidApp();
  [[nodiscard]] settings::SettingsAndroidContext androidContext(float scale);
  void addAndroidContent(float scale);
  void chooseAndroidFile();
  [[nodiscard]] bool androidShown() const;
  // Who records now: app name and "microphone" or "camera".
  [[nodiscard]] std::vector<std::pair<std::string, std::string>> androidRecording() const;
  void addAgentsContent(float scale);
  [[nodiscard]] bool agentsShown() const;
  void onAgentsPageChanged();
  void onAgentAtWorkChanged();
  void updateAgentAtWork(Renderer& renderer);
  // The keys of the first shortcut whose action it is, as they stand on the keyboard; empty without one.
  [[nodiscard]] std::string shownChord(const std::function<bool(const std::string& action)>& isIt) const;
  void openPrinterAddressSheet();
  void addGesturesContent(settings::SettingsControlFactory& factory);
  void addWindowRulesContent(float scale);
  // How the windows of the app with this id open.
  void openWindowRuleSheet(std::string appId);
  [[nodiscard]] std::string windowAppId(const DesktopEntry& entry) const;
  void addSoundContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  void addUsersContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  void addLoginScreenContent(float scale);
  void switchLoginScreen(std::string unit);
  void addPrivacyContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  // Asks polkit (org.andromeda.biometrics.manage) before a fingerprint change; `then` runs only when allowed.
  // With `enrollTicket` (from m_enrollAuth) the answer, allowed or denied, is dropped once the ticket is stale.
  void authorizeBiometrics(
      std::function<void()> then, std::optional<LatestRequest::Ticket> enrollTicket = std::nullopt
  );
  // The enrollment sheet over the Face Unlock or Fingerprint page; start the enrollment only when it opened.
  bool openEnrollSheet(bool face, float scale);
  void addPowerContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  void addWorkspacesContent(float scale);
  void addAboutContent(float scale);
  void addAutomationContent(float scale);
  void addServicesContent(float scale, const std::function<settings::SettingsContentContext()>& contentContext);
  void openHookRuleEditor(std::optional<std::size_t> hookIndex, std::optional<std::size_t> commandIndex);
  void openDetail(std::string detail);
  void leaveDetail();
  void createNewUser();
  void clearNewUser();
  void pushNavEntry(NavEntry entry);
  void editDisplay(OutputHeadConfig config);
  void addColorProfile(std::string target);
  void applyDisplays(std::vector<OutputHeadConfig> config);
  void finishDisplayConfirm(bool keep);
  void startDisplayConfirm();
  [[nodiscard]] settings::OpenPart openParts();
  [[nodiscard]] bool lockVideoBroken(const std::string& file);
  void choosePicture();
  void renameAccount(std::string name);
  std::string m_fullNameError;
  std::string m_lockVideoFile; // the last video asked about
  bool m_lockVideoBroken = false;
  void showOnDisplay(const std::string& target, const std::string& source);
  // Mirroring or HDR: writes the way back, makes the change and asks the same question as an Apply.
  void changeAndAsk(
      const std::string& target, std::optional<std::string> mirrorBefore, std::optional<std::string> hdrBefore,
      const std::function<void()>& change
  );
  // Puts back the displays of m_displayUndo that are connected; tries again when that fails or a display comes.
  void undoDisplays();
  void retryUndoDisplays();
  // Keeps the displays that still have to go back in the state file.
  void saveDisplayUndo();
  [[nodiscard]] bool displaysInUse() const noexcept {
    return m_displayConfirmSecondsLeft != 0 || !m_displayUndo.empty();
  }
  // The binding outlives the window while a confirmation runs or a display still has to go back.
  void releaseDisplaysAfterClose();
  void maybeOpenPendingEditor();
  void applyPendingContentScrollTarget(float margin);
  void scrollFocusedAreaIntoView(class InputArea* area);
  void clearStatusMessage();
  void clearTransientSettingsState();
  void finishSettingsWrite(
      bool changed, bool forceSceneRebuild, bool pageResetPathsChanged, bool registryAlreadyCurrent,
      bool rebuildWhenUnchanged = false
  );
  void openActionsMenu();
  // A menu under `anchor`, or closes the one that is open; `chosen` gets the entry's id once the menu is gone.
  void openMenu(const Node* anchor, std::vector<ContextMenuControlEntry> entries, std::function<void(int)> chosen);
  void openConfigExportDialog();
  void showDeleteAlert(std::string title, std::string body, std::string action, std::function<void()> onConfirm);
  void openBarWidgetAddPopup(const std::vector<std::string>& lanePath);
  // Request is taken by value because opening the popup can close the sheet that owns the forwarding control.
  void openSearchPickerPopup(settings::SearchPickerOpenRequest request);
  void openMonitorOverrideCreateDialog(std::optional<std::string> barName);
  void openSessionActionEntryEditor(std::size_t index);
  void syncSessionActionInlineSummary(std::size_t index, const SessionAction& row);
  void openNotificationFilterEntryEditor(std::size_t index);
  void openCalendarAccountEditor(std::optional<std::string> accountId, std::function<void()> onClosed = {});
  // Calendar events come on with the step and go back off when it closes without a new account.
  void openNewCalendarAccountEditor();
  void openWidgetInspectorEditor(std::vector<std::string> laneListPath, std::string widgetName);
  void openCapsuleGroupEditor(std::vector<std::string> laneListPath, std::string groupId);
  void openPluginSourceCreateEditor(std::optional<PluginSourceConfig> existing = std::nullopt);
  void openPluginSettingsEditor(std::string pluginId);
  void openPluginStore();
  void openBarWidgetEditorSheet(
      std::string title, std::function<void(Flex&)> populate, std::function<void()> removeAction = nullptr
  );
  void closeWidgetInspectorPopup();
  void saveSupportReport();
  void saveConfigExport(settings::ConfigExportMode mode);
  [[nodiscard]] bool headerDragRegionContains(float sceneX, float sceneY) const;
  void setSettingOverride(std::vector<std::string> path, ConfigOverrideValue value);
  void setSettingOverrides(std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> overrides);
  void clearSettingOverride(std::vector<std::string> path);
  void clearSettingOverrides(std::vector<std::vector<std::string>> paths);
  void mutateSettingOverrides(
      std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> overrides,
      std::vector<std::vector<std::string>> clears, std::vector<OverrideStash> stashes
  );
  // Reverts a bar lane to the config file, including the capsule groups that lane holds.
  void resetBarLane(std::vector<std::string> lanePath);
  void renameWidgetInstance(
      std::string oldName, std::string newName,
      std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> referenceOverrides
  );
  void createBar(std::string name);
  void renameBar(std::string oldName, std::string newName);
  void deleteBar(std::string name);
  void moveBar(std::string name, int direction);
  void createMonitorOverride(std::string barName, std::string match);
  void renameMonitorOverride(std::string barName, std::string oldMatch, std::string newMatch);
  void deleteMonitorOverride(std::string barName, std::string match);
  void createDockMonitorOverride(std::string match);
  void renameDockMonitorOverride(std::string oldTableName, std::string newMatch);
  void deleteDockMonitorOverride(std::string tableName);
  [[nodiscard]] float uiScale() const;

  [[nodiscard]] std::optional<LayerPopupParentContext> topmostPopupParentContext() const;
  void dismissOpenSelectDropdown();

  ShellWaylandConnection* m_wayland = nullptr;
  zwp_keyboard_shortcuts_inhibitor_v1* m_shortcutsInhibitor = nullptr;
  CompositorPlatform* m_platform = nullptr;
  ThumbnailService* m_thumbnails = nullptr;
  const noctalia::theme::ThemeService* m_themeService = nullptr;
  WallpaperScanner m_wallpaperScanner;
  std::string m_wallpaperDisplay;
  std::uint64_t m_shownFocusRevision = 0; // of the Focus the Notifications page shows
  std::string m_keyTryText;               // typed into Keyboard's try box
  std::string m_wallpaperDayPart = "morning";
  settings::DayPictureFiles m_wallpaperDayFiles;
  std::vector<wallpaper::ReplacedSelection> m_replacedWallpapers;
  ConfigService* m_config = nullptr;
  scripting::PluginManager* m_pluginManager = nullptr;
  // Expires with the window; worker completions posted through DeferredCall check it first.
  std::shared_ptr<void> m_aliveGuard = std::make_shared<char>();
  // Cached PluginManager::list() — discovery can spawn git, so refresh it off the UI path.
  std::vector<scripting::PluginStatus> m_pluginList;
  bool m_pluginListDirty = true;
  bool m_pluginListRefreshInFlight = false;
  RequestEpoch m_pluginListRefresh;
  // The plugin store sheet is the sheet currently on screen, so plugin events may rebuild
  // the sheet body; any other editor sheet must be left alone.
  bool m_pluginStoreSheetOpen = false;
  // The store opens only from its latest request; a section change or another modal cancels it.
  LatestRequest m_pluginStoreRequest;
  // Plugin catalog scroll state outlives both the store sheet and its async file callbacks.
  ScrollViewState m_pluginStoreScrollState;
  scripting::PluginFileCache m_pluginFileCache;
  RenderContext* m_renderContext = nullptr;
  DependencyService* m_dependencies = nullptr;
  UPowerService* m_upower = nullptr;
  AccountsService* m_accounts = nullptr;
  CalendarService* m_calendarService = nullptr;
  std::optional<std::uint64_t> m_calendarCallbackId;
  std::uint64_t m_calendarSyncStatusRevision = 0;
  NotificationManager* m_notificationManager = nullptr;
  ClipboardService* m_clipboardService = nullptr;
  IpcService* m_ipcService = nullptr;
  AsyncTextureCache* m_asyncTextures = nullptr;
  std::vector<Label*> m_sessionActionSummaryLabels;
  std::shared_ptr<std::vector<SessionAction>> m_sessionActionsEditState;

  // m_sceneRoot must be destroyed before m_animations — ~Node() calls cancelForOwner().
  AnimationManager m_animations;
  std::unique_ptr<ToplevelSurface> m_surface;
  Signal<bool> m_activeChanged; // for window buttons that dim with the window
  std::unique_ptr<Node> m_sceneRoot;
  Flex* m_mainContainer = nullptr; // Outer Flex inside m_sceneRoot, sized to the window
  Box* m_panelBackground = nullptr;
  // Settings window glass (CLAUDE.md): the whole window shows the glass background.
  bool m_glassWindow = false;
  void applyBackgroundFill(Box& box) const;
  // Last blur region sent; nullopt = none.
  std::optional<InputRect> m_blurSent;
  void syncBlur();
  // The pages this computer has, in the order of the first screen.
  std::vector<const settings::SettingsPage*> m_pages;
  // What the first screen says now, so a service that reports nothing new costs no rebuild.
  struct HomeShown {
    const settings::SettingsPage* page = nullptr;
    std::string value;
    std::optional<bool> on;
  };
  std::vector<HomeShown> m_homeShown;
  std::unordered_map<const settings::SettingsPage*, Label*> m_homeValues;
  // The part of the page that is being drawn; empty between builds.
  std::string_view m_buildPart;
  // The sidebar's own button hides it for as long as the window is open.
  bool m_sidebarHidden = false;
  bool m_sidebarBuilt = false;
  ScrollViewState m_sidebarScrollState;
  ScrollView* m_sidebarScroll = nullptr;
  const Node* m_sidebarSelected = nullptr;
  // The registry's sections that this computer has.
  std::vector<settings::SettingsSection> m_sections;
  // What the last scene showed, so that only the way between the first screen and a page fades.
  bool m_sceneWasHome = false;
  // The search button was pressed: the field stays in the header until the way back.
  bool m_searchOpen = false;
  std::int64_t m_openedAt = 0; // seconds since the epoch
  Node* m_headerRow = nullptr;
  Button* m_actionsMenuButton = nullptr;
  Flex* m_contentContainer = nullptr;
  // Puts metrics::livePageColumn() on the scene.
  void applyPageLayout(float scale);
  // Pinned under the content scroll view; a page that adds nothing leaves it hidden.
  Flex* m_pageFooter = nullptr;
  Flex* m_groupJumpRow = nullptr;
  ScrollView* m_contentScrollView = nullptr;
  std::unique_ptr<ContextMenuPopup> m_actionsMenuPopup;
  std::unique_ptr<settings::WidgetAddPopup> m_widgetAddPopup;
  std::unique_ptr<settings::ConfigExportDialogModal> m_configExportDialogModal;
  std::unique_ptr<SearchPickerPopup> m_searchPickerPopup;
  InputDispatcher m_inputDispatcher;
  settings::SettingsModalHost m_modalHost;
  std::unique_ptr<settings::SettingsDialogPresenter> m_dialogPresenter;
  std::unique_ptr<settings::SettingsSheetModal> m_editorSheetModal;
  std::shared_ptr<settings::SetupController> m_setup;
  std::unique_ptr<settings::SettingsControlFactory> m_editorSheetFactory;
  std::vector<std::string> m_editorSheetListPath;
  std::unique_ptr<SelectDropdownPopup> m_selectPopup;
  bool m_pointerInside = false;
  wl_output* m_output = nullptr;
  std::uint32_t m_minWidthHint = 0;
  std::uint32_t m_minHeightHint = 0;

  std::uint32_t m_lastSceneWidth = 0;
  std::uint32_t m_lastSceneHeight = 0;
  float m_builtScale = 1.0F; // the ui_scale the scene was built at
  ScrollViewState m_contentScrollState;
  std::vector<settings::SettingEntry> m_settingsRegistry;
  // The rows without any change, while Your Changes shows them.
  std::vector<settings::SettingEntry> m_defaultsRegistry;
  std::size_t m_undoneHere = 0; // undone since Your changes was opened, so it can offer to put them back
  bool m_rebuildRequested = false;
  // The grouped card fill the content was built with: frameColors() holds a fixed colour of the resolved scheme.
  ColorSpec m_builtCardFill;
  bool m_contentRebuildRequested = false;
  bool m_settingsRegistryRefreshRequested = false;
  bool m_filterRowRefreshRequested = false;
  bool m_outsideConfigChange = false;
  bool m_deferredRebuildQueued = false;
  bool m_rebuildHeld = false; // a rebuild would close the open menu: it waits for the menu to close
  bool m_deferredSceneRebuild = false;
  std::string m_sceneLanguage; // the sidebar and the search field stay until a new scene, so a new language needs one
  bool m_deferredRefreshRegistry = false;
  bool m_deferredRefreshFilterRow = false;
  bool m_deferredRebuildEditorSheet = false;
  bool m_focusSearchOnRebuild = false;
  Input* m_settingsSearchInput = nullptr;
  bool m_scrollToPendingContentTarget = false;
  // While restoring focus after a content rebuild, defer scroll-into-view until the scene is laid
  // out; applying it against un-positioned nodes would collapse the scroll offset to the top.
  bool m_deferFocusScrollToLayout = false;
  Node* m_pendingContentScrollTarget = nullptr;
  std::string m_searchQuery;
  Timer m_searchDebounceTimer;
  Timer m_columnRebuildTimer;
  // Exists only while the Displays section is showing.
  std::unique_ptr<OutputManagement> m_outputManagement;
  std::unique_ptr<MirrorControl> m_mirrorControl;
  // Read when the page opens and after adding one.
  std::vector<settings::ColorProfileFile> m_colorProfiles;
  std::vector<OutputHeadConfig> m_displayEdits;
  // The server state m_displayEdits was last reconciled with.
  std::vector<OutputHeadConfig> m_displayBaseline;
  // The displays from before an Apply that was not kept; each stays until it is back.
  std::vector<settings::DisplayBefore> m_displayUndo;
  std::vector<OutputHeadConfig> m_displayTried;
  settings::DisplaysPageState m_displaysPage;
  settings::DockPageState m_dockPage;
  bool m_barMore = false; // the System bar page shows its rare rows
  std::optional<settings::BarRemoval> m_barRemoval;
  // The part opened from its row; kept while the page stays.
  std::string m_openPagePart;
  // The row of a part that opens from a row, in `card` with its neighbours; true while the part stands open.
  [[nodiscard]] bool addPartRow(const settings::SettingsPart& part, Flex*& card, float scale);
  std::string m_openPart; // the part of the page standing open
  std::string m_accessDoor; // the need the Accessibility page shows
  Timer m_displayUndoTimer;
  int m_displayUndoTries = 0;
  std::vector<std::uint64_t> m_displayHeads; // connected at the last change, by OutputHead::id
  Timer m_displayConfirmTimer;
  int m_displayConfirmSecondsLeft = 0;
  // The countdown text of the Keep/Revert bar, updated in place: a content rebuild would drop a Keep press in progress.
  Label* m_displayConfirmLabel = nullptr;
  std::string m_displayError;
  // Shown in the action bar after a revert, until the next edit.
  std::string m_displayNote;
  std::string m_selectedDisplay;
  // The Displays page's brightness slider, while the page is built.
  Slider* m_displayBrightness = nullptr;
  // Exists while the window is open, on compositors that advertise dsk_settings_manager_v1.
  std::unique_ptr<SettingsControl> m_compositorSettings;
  std::string m_shownCompositorFailure;
  bool m_compositorPagesShown = false;
  settings::ShortcutDraft m_shortcutDraft;
  std::string m_recordingShortcutRow;
  std::optional<xkb::Catalog> m_xkbCatalog;
  SystemBus* m_systemBus = nullptr;
  setup::Folder* m_setupFolder = nullptr;
  setup::Steps* m_setupSteps = nullptr;
  SessionBus* m_sessionBus = nullptr;
  // Exists only while the Date & Time section is showing.
  std::unique_ptr<TimeDateService> m_timeDateService;
  // Exists only while the Language & Region section is showing (also uses m_xkbCatalog).
  std::unique_ptr<LocaleService> m_localeService;
  FileWatcher* m_fileWatcher = nullptr;
  // Live while the Default Apps section is showing.
  FileWatcher::WatchId m_mimeAppsWatchId = -1;
  // Set by openToBarWidget (e.g. middle-click on a bar widget) / openToPlugin and consumed after
  // the Settings scene is available so the requested editor can be mounted into it.
  std::string m_pendingOpenWidgetInspectorName;
  std::string m_pendingOpenPluginSettingsId;
  bool m_pendingAddCalendarAccount = false;
  std::string m_pendingOpenWindowRule;
  std::string m_editingWidgetName;
  std::string m_editingCapsuleGroupId;
  std::string m_pendingDeleteWidgetSettingPath;
  std::string m_renamingWidgetName;
  // Gesture action row (by its config path, so per widget) whose chosen command still needs its argument typed.
  std::string m_pendingGestureKey;
  std::string m_pendingGestureVerb;
  // The widget whose actions group is unfolded, empty when none. Keyed by widget rather than a
  // plain flag so the group survives the rebuild an edit triggers, but starts folded on every
  // other widget.
  std::string m_actionsExpandedFor;
  // Expanded setting groups per page, keyed by content section key (pageScopeKey).
  // A page gets its default expansion (first group) when first rendered.
  std::unordered_map<std::string, std::unordered_set<std::string>> m_expandedSettingGroups;
  std::string m_creatingBarName;
  std::string m_renamingBarName;
  std::string m_renamingMonitorOverrideBarName;
  std::string m_renamingMonitorOverrideMatch;
  std::string m_renamingDockMonitorOverride;
  std::string m_selectedBarName;
  std::string m_selectedMonitorOverride;
  std::string m_selectedSection;
  // Back/forward history of visited pages; m_navIndex is the current entry.
  std::vector<NavStep> m_navHistory;
  std::size_t m_navIndex = 0;
  std::string m_detail;
  std::function<INetworkService*()> m_networkProvider;
  std::function<NmHotspot*()> m_hotspotProvider;
  std::function<BluetoothService*()> m_bluetoothProvider;
  // Created when the Printers page first shows.
  std::unique_ptr<PrintersModel> m_printers;
  std::unique_ptr<AndroidModel> m_android;
  std::vector<std::pair<std::string, std::string>> m_androidRecording; // as the page shows it
  std::unique_ptr<AgentsModel> m_agents;
  settings::AgentAtWork m_agentAtWork;
  Timer m_agentsRetry;
  std::shared_ptr<std::string> m_androidFilter = std::make_shared<std::string>();
  std::function<void(bool)> m_setOneAlert;
  // Created when the Network page first shows.
  std::unique_ptr<settings::VpnPage> m_vpnPage;
  bool m_vpnDropping = false; // A file is dragged over a page that takes it.
  std::function<ProxyService*()> m_proxyProvider;
  std::unique_ptr<settings::ProxyPage> m_proxyPage;
  std::function<PipeWireService*()> m_audioProvider;
  std::function<BrightnessService*()> m_brightnessProvider;
  std::function<MprisService*()> m_mprisProvider;
  std::function<LinkService*()> m_linkProvider;
  std::function<SpeechModels*()> m_speechModels;
  std::function<ModelList<picture_text::Client>*()> m_pictureTextModels;
  std::function<PowerProfilesService*()> m_powerProfilesProvider;
  std::function<PowerConfigService*()> m_powerConfigProvider;
  IdleInhibitor* m_idleInhibitor = nullptr;
  WindowRulesService* m_windowRules = nullptr;
  // Gestures shown with a menu for each way while the window is open.
  std::set<std::string, std::less<>> m_splitGestures;
  std::function<SystemHealthService*()> m_systemHealthProvider;
  std::function<SoftwareUpdateService*()> m_softwareUpdateProvider;
  std::function<std::vector<std::pair<std::string, std::string>>()> m_hookFailuresProvider;
  std::function<void()> m_restartSession;
  std::function<ActivityMonitor*()> m_activityProvider;
  const ActivityDetails* m_activityDetails = nullptr;
  ScreenTimeService* m_screenTime = nullptr;
  std::function<void(const std::string&)> m_openActivityApp;
  std::string m_soundSignature;
  settings::SpeakerTuning* m_speakerTuning = nullptr;
  Signal<>::ScopedConnection m_speakerTuningChanged;
  Slider* m_soundOutputSlider = nullptr;
  Slider* m_soundInputSlider = nullptr;
  // The Wi-Fi network whose password row is open, and the text typed so far.
  settings::WifiJoinForm m_wifiJoin;
  settings::WifiPageState m_wifiPage;
  std::function<BluetoothAgent*()> m_bluetoothAgentProvider;
  settings::BluetoothPageState m_bluetoothPage;
  std::function<EasyEffectsService*()> m_effectsProvider;
  std::function<void()> m_testSound;
  settings::SoundPageState m_soundPage;
  std::unique_ptr<sdbus::IProxy> m_portalProxy;
  // The Control Center page a view of this window draws (hotspot, join with a code), and its view's name.
  std::unique_ptr<control_center::DetailPage> m_hosted;
  std::string m_hostedId;
  WifiSearch m_wifiSearch;
  BluetoothSearch m_bluetoothSearch;
  // The 802.1X sign-in sheet of one network; made when the first enterprise network is opened.
  std::unique_ptr<network_sign_in::EnterpriseSignIn> m_signIn;
  INetworkService* m_signInNetwork = nullptr;
  settings::NewUserDraft m_newUser;
  bool m_renaming = false;
  // Problems page: nullopt until coredumpctl answers; reloaded each time the page opens.
  std::optional<std::vector<settings::CrashRecord>> m_crashRecords;
  bool m_crashRecordsLoading = false;
  bool m_crashRecordsAvailable = true;
  bool m_softwareUpdateRead = false;
  // The failure whose technical text Software Update shows; empty = none.
  std::string m_softwareUpdateDetails;
  std::vector<std::pair<std::uint32_t, Slider*>> m_soundProgramSliders;
  std::string m_renameError;
  // About: hostname1 properties (async GetAll, kept current by PropertiesChanged) and hardware read on the worker.
  settings::AboutFacts m_aboutFacts;
  bool m_aboutRequested = false;
  std::unique_ptr<sdbus::IProxy> m_hostnameProxy;
  // Apps and Services: Background portal grants (via m_permissions) and MPRIS players, reloaded when the page opens.
  std::vector<AppPermissions::Grant> m_backgroundGrants;
  bool m_backgroundLoaded = false;
  // (bus name suffix, Identity) of each running MPRIS player.
  bool m_servicesRequested = false;
  // Language: (locale id, display name) for every supported locale, built once on the worker.
  std::vector<std::pair<std::string, std::string>> m_localeNames;
  bool m_localeNamesRequested = false;
  bool m_userDeleteBusy = false;
  std::unique_ptr<BiometricEnrollment> m_enroll;
  // After m_enroll: it closes first, and its close stops a running enrollment.
  std::unique_ptr<settings::BiometricEnrollSheet> m_enrollSheet;
  // A fingerprint enrollment waiting on polkit. A newer Add or Try Again, closing the sheet and leaving the page
  // cancel it, so a late answer opens no sheet and starts no enrollment.
  LatestRequest m_enrollAuth;
  std::unique_ptr<SensorAvailability> m_sensors;
  std::pair<bool, bool> m_biometricPresence{false, false}; // face, fingerprint at the last registry build
  std::string m_privacyStatus;
  settings::PasswordDraft m_passwordDraft;
  std::unique_ptr<AppPermissions> m_permissions;
  std::vector<settings::AccessKindView> m_access;
  void loadAppAccess();
  settings::global_shortcuts::State m_globalShortcuts;
  std::set<std::string> m_toggledShortcutApps;
  // Feeds the Global Shortcuts page an event and runs its actions: compositor IPC, chord capture, the remove alert.
  void globalShortcutsEvent(settings::global_shortcuts::Event event, float scale);
  [[nodiscard]] std::optional<std::vector<settings::global_shortcuts::App>> fetchGlobalShortcuts() const;
  settings::TrustedAppsView m_trustedApps;
  void loadTrustedApps();
  void addTrustedApp();
  void removeTrustedApp(const std::string& path);
  [[nodiscard]] std::unique_ptr<Node> appIcon(const DesktopEntry& entry, float size);
  // Leaving the page or closing the window: a running enroll releases the camera or reader, typed passwords go.
  void leavePrivacy();
  void leaveSignIn();
  // Ends the Global Shortcuts page's edit and the compositor chord capture behind it.
  void leaveGlobalShortcuts();
  void ensureEnrollment();
  void ensureSensors();
  void changePassword();
  std::string m_userDeleteError;
  // Settings › Users › Login Screen: result of the last switch, shown under the select.
  std::string m_loginScreenStatus;
  bool m_loginScreenError = false;
  // The login screen chosen, while the switch is out.
  Requested<std::string> m_loginScreen;
  // Config path (or "section/title" for pathless rows) of the row a search result opened; shown highlighted.
  std::string m_highlightKey;
  // A section id that settings-open named: its first group scrolls to the top of the page once it is built.
  std::string m_scrollSection;
  std::string m_reopenAfterWidgetEditorSection;
  std::string m_statusMessage;
  std::string m_pendingResetPageScope;
  bool m_forceEnTranslation = false;
  bool m_statusIsError = false;
  bool m_pendingEncryptedStorageReset = false;
  std::function<void()> m_openDesktopWidgetEditor;
  std::function<void()> m_openLockscreenWidgetEditor;
  std::function<void()> m_openWallpaperPanel;
  std::function<void()> m_openLockWallpaper;
  std::function<void()> m_onClosed;
  std::function<void()> m_syncGreeterAppearance;
  std::function<bool()> m_greeterSyncAvailable;
  std::function<std::string()> m_wallpaperAccent;
  std::function<AccentChoices(bool light)> m_accentChoices;
  std::function<void()> m_gameLimitsChanged;
  std::function<std::optional<std::pair<std::string, double>>()> m_gameLimitHeld;
  bool m_gameFastAsked = false; // whether a refusal from the displays answers the last press on Games
  std::string m_gameRuleFailed; // why the compositor turned down the last added or removed game
  bool m_ruleSheetOpen = false; // the editor sheet shows a window rule
  std::function<void()> m_resetLauncherUsage;
  std::function<void()> m_resetScreenTime;
  std::function<void()> m_openScreenTime;
  std::function<const LocationService*()> m_locationProvider;
  std::function<std::optional<std::size_t>()> m_activityFlaggedCount;
  std::function<void()> m_openActivity;
  std::function<void()> m_resetEncryptedStorage;
};
