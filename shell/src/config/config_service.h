#pragma once

#include "config/change_journal.h"
#include "config/config_migrations.h"
#include "config/config_types.h"
#include "config/schema/diagnostics.h"
#include "config/state_store.h"
#include "core/files/directory_watcher.h"
#include "core/files/file_watcher.h"
#include "core/timer_manager.h"
#include "protocols/toml.h"
#include "ui/ui_settings.h"

#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class IpcService;
class NotificationManager;

// Diagnostics a caller already computed for an override mutation, so validation does not merge
// and validate the same tables again. Null members are computed on demand.
struct OverrideDiagnostics {
  const noctalia::config::schema::Diagnostics* baseline = nullptr;  // for the persisted overrides
  const noctalia::config::schema::Diagnostics* candidate = nullptr; // for the candidate table
};

// Settings overrides file in stateDir. Renames a legacy overrides.toml there to it once.
[[nodiscard]] std::string resolveOverridesPath(const std::string& stateDir);

class ConfigService : public UiSettings {
public:
  using ReloadCallback = std::function<void()>;
  using ChangeCallback = std::function<void()>;

  // RAII scope that coalesces wallpaper changes: any setWallpaperPath() calls
  // inside the scope skip the per-call callback, and a single callback is
  // fired on scope exit if anything actually changed.
  class WallpaperBatch {
  public:
    explicit WallpaperBatch(ConfigService& config);
    ~WallpaperBatch();
    WallpaperBatch(const WallpaperBatch&) = delete;
    WallpaperBatch& operator=(const WallpaperBatch&) = delete;

  private:
    ConfigService& m_config;
  };

  // Without `dirs` (tests, tools) the config does not follow file changes.
  explicit ConfigService(DirectoryWatcher* dirs = nullptr);
  ~ConfigService() override;

  ConfigService(const ConfigService&) = delete;
  ConfigService& operator=(const ConfigService&) = delete;

  [[nodiscard]] const Config& config() const noexcept { return m_config; }
  [[nodiscard]] float uiScale() const override { return m_config.accessibility.uiScale; }
  [[nodiscard]] ShadowStyle shadowStyle() const override { return m_config.shell.shadow; }
  [[nodiscard]] std::shared_ptr<const toml::table> configTable() const noexcept { return m_configTable; }
  [[nodiscard]] bool isLockScreenEnabled() const noexcept { return ::isLockScreenEnabled(m_config.lockscreen); }
  [[nodiscard]] bool shouldLockBeforeSuspend() const noexcept { return ::shouldLockBeforeSuspend(m_config.lockscreen); }
  [[nodiscard]] bool shouldLockAfterScreenOff() const noexcept {
    return ::shouldLockAfterScreenOff(m_config.lockscreen);
  }
  // Which sections changed in the reload currently being dispatched. Valid while
  // reload callbacks run; subscribers consult it to skip unaffected work.
  [[nodiscard]] const ConfigChangeSet& lastChange() const noexcept { return m_lastChange; }
  [[nodiscard]] const std::string& lastMutationError() const noexcept { return m_lastMutationError; }
  [[nodiscard]] bool matchesKeybind(KeybindAction action, std::uint32_t sym, std::uint32_t modifiers) const;
  [[nodiscard]] std::string buildSupportReport() const;
  [[nodiscard]] std::string buildMergedUserConfig() const;
  [[nodiscard]] std::string buildEffectiveConfig() const;
  [[nodiscard]] static std::string buildMergedUserConfigFromSources(
      std::string_view configDir, std::string_view settingsPath, std::string* error = nullptr
  );
  [[nodiscard]] static std::string buildEffectiveConfigFromSources(
      std::string_view configDir, std::string_view settingsPath, std::string* error = nullptr
  );
  [[nodiscard]] bool shouldRunSetupWizard() const;
  [[nodiscard]] std::optional<bool> stateBool(std::string_view owner, std::string_view key) const;
  [[nodiscard]] bool stateOwnerValid(std::string_view owner) const;
  [[nodiscard]] bool stateContains(std::string_view owner, std::string_view key) const;
  [[nodiscard]] const std::string& stateParseError() const noexcept { return m_stateStore.parseError(); }
  [[nodiscard]] std::optional<std::vector<std::string>>
  stateStringArray(std::string_view owner, std::string_view key) const;
  bool setStateStringArray(std::string_view owner, std::string_view key, const std::vector<std::string>& value);
  [[nodiscard]] std::optional<std::string> stateString(std::string_view owner, std::string_view key) const;
  [[nodiscard]] const noctalia::config::LegacyConfigIssues& legacyConfigIssues() const noexcept {
    return m_legacyConfigIssues;
  }

  // The optional label is used only for opt-in reload profiling (ANDROMEDA_PROFILE);
  // unlabeled subscribers are reported by registration index.
  void addReloadCallback(ReloadCallback callback, std::string_view label = {});
  void setNotificationManager(NotificationManager* manager);
  // A user-facing save that failed on disk: one critical notification names the file, and each live subscriber (an
  // open Settings window) shows the error. The change stays applied in memory until the next start.
  void notifySaveFailed(const std::filesystem::path& path);
  void addSaveFailedCallback(std::weak_ptr<const void> owner, std::function<void()> callback);
  void forceReload();
  // forceReload() with every section marked changed, for edits that no config diff shows (token values changed).
  void reloadAllSections();
  // Called with each loaded config and the theme-overrides.toml text read in that load (nullopt: no file or not
  // readable); returns true when it changed the token values. Config defaults read tokens, so a true return builds
  // the config again and marks every section changed. Runs at once on the loaded config.
  using TokenSource = std::function<bool(const Config&, const std::optional<std::string>& themeOverridesText)>;
  void setTokenSource(TokenSource source);

  void registerIpc(IpcService& ipc);

  // Persisted wallpaper paths (written to overrides.toml, app-managed).
  [[nodiscard]] std::string getWallpaperPath(const std::string& connectorName) const;
  [[nodiscard]] const std::unordered_map<std::string, std::string>& monitorWallpaperPaths() const {
    return m_monitorWallpaperPaths;
  }
  [[nodiscard]] std::string getDefaultWallpaperPath() const;
  // First-run bundled wallpaper, else last applied, else default. Drives palette generation and template previews.
  [[nodiscard]] std::string getPaletteWallpaperPath() const;
  // Greeter sync fallback when no monitor-specific path is chosen.
  [[nodiscard]] std::string getGreeterSyncWallpaperPath() const;
  void setWallpaperPath(const std::optional<std::string>& connectorName, const std::string& path);
  void setWallpaperChangeCallback(ChangeCallback callback);

  [[nodiscard]] const std::vector<WallpaperFavorite>& wallpaperFavorites() const noexcept;
  [[nodiscard]] bool isWallpaperFavorite(std::string_view path) const;
  [[nodiscard]] const WallpaperFavorite* wallpaperFavorite(std::string_view path) const;
  void addWallpaperFavorite(std::string path, const std::optional<WallpaperFavorite>& preset = std::nullopt);
  void removeWallpaperFavorite(std::string_view path);
  void setWallpaperFavoriteThemeMode(std::string_view path, ThemeMode themeMode);
  void applyWallpaperSelection(
      const std::optional<std::string>& connectorName, const std::string& path, const WallpaperFavorite* applyTheme,
      const std::vector<std::string>& allConnectors
  );

  // Add/remove a plugin id ("author/plugin") from the effective [plugins].enabled
  // list. Persists the resulting override list to overrides.toml and triggers the
  // reload pipeline. No-op if already in that state.
  void setPluginEnabled(std::string_view pluginId, bool enabled);
  // The ids the user's files turn on, also while safe mode keeps them out of config().
  [[nodiscard]] const std::vector<std::string>& savedPlugins() const noexcept { return m_savedPlugins; }

  // Add (replacing any same-named entry) or remove a plugin source in
  // [[plugins.source]], then trigger the reload pipeline.
  void addPluginSource(const PluginSourceConfig& source);
  void removePluginSource(std::string_view name);

  // Persist the global [plugins].auto_update mode to overrides.toml and trigger the
  // reload pipeline. Drives background auto-update of git sources per mode.
  void setPluginsAutoUpdate(PluginAutoUpdateMode mode);

  // Persist a theme-mode override to overrides.toml and trigger the reload pipeline.
  void setThemeMode(ThemeMode mode);
  // A scheme another program set in the compositor: becomes the theme mode, unless files that wait to be read change
  // the mode themselves (an import or its undo) or already give this one.
  void adoptThemeMode(ThemeMode mode);
  // Answers each adoptThemeMode(), before the mode is saved.
  void setThemeModeDecidedCallback(std::function<void(bool adopted)> callback) { m_themeModeDecided = std::move(callback); }
  // Persist `[theme].source` and the palette field for that source, then reload.
  // Persist dock enabled override to overrides.toml and trigger the reload pipeline.
  void setDockEnabled(bool enabled);
  // Persist desktop widget layout/editor state to overrides.toml and trigger the reload pipeline.
  // The first write over a version 2 layout keeps a copy of it first, so it returns true while that copy is pending; a
  // copy that failed is tried again by the next save. False: nothing was saved, as for a layout of a newer version.
  bool setDesktopWidgetsState(const DesktopWidgetsConfig& desktopWidgets);
  // The last write of the overrides file, or of that copy, failed: what runs is not on disk until a save succeeds.
  [[nodiscard]] bool overridesUnwritten() const noexcept { return m_overridesUnwritten; }
  // The overrides file holds the desktop layout; otherwise it comes from config.toml, or there is none.
  [[nodiscard]] bool desktopWidgetsInOverrides() const;
  bool setLockscreenWidgetsState(const LockscreenWidgetsConfig& lockscreenWidgets);
  // Persist app-owned UI/runtime state to state.toml. This does not affect Config reloads.
  bool setStateBool(std::string_view owner, std::string_view key, bool value);
  bool setStateString(std::string_view owner, std::string_view key, std::string_view value);
  bool clearStateOwner(std::string_view owner);
  void markSetupWizardCompleted();
  [[nodiscard]] bool hasOverride(const std::vector<std::string>& path) const;
  [[nodiscard]] bool hasEffectiveOverride(const std::vector<std::string>& path) const;
  // The config as it reads without the Settings override at `path`: what undoing it returns to.
  [[nodiscard]] std::optional<Config> configWithoutOverride(const std::vector<std::string>& path) const;
  // The config as the files alone make it.
  [[nodiscard]] std::optional<Config> configWithoutOverrides() const;
  // Lane content as the settings GUI presents it: the widget list plus the capsule groups it
  // references, so moving a widget into a lane's group still reports the lane as overridden.
  [[nodiscard]] bool hasEffectiveBarLaneOverride(const std::vector<std::string>& lanePath) const;
  // Reverts a lane to the config file: drops the lane-list override and restores the capsule groups
  // that lane references, leaving groups owned by other lanes alone.
  bool resetBarLaneOverride(const std::vector<std::string>& lanePath, bool* changed = nullptr);
  [[nodiscard]] bool isOverrideOnlyBar(std::string_view name) const;
  [[nodiscard]] bool isOverrideOnlyCalendarAccount(std::string_view id) const;
  [[nodiscard]] bool canMoveBarOverride(std::string_view name, int direction) const;
  [[nodiscard]] bool canDeleteBarOverride(std::string_view name) const;
  [[nodiscard]] bool isOverrideOnlyMonitorOverride(std::string_view barName, std::string_view match) const;
  [[nodiscard]] bool isOverrideOnlyDockMonitorOverride(std::string_view tableName) const;
  bool createBarOverride(std::string_view name);
  bool moveBarOverride(std::string_view name, int direction);
  bool renameBarOverride(std::string_view oldName, std::string_view newName);
  bool deleteBarOverride(std::string_view name);
  bool createMonitorOverride(std::string_view barName, std::string_view match);
  bool renameMonitorOverride(std::string_view barName, std::string_view oldMatch, std::string_view newMatch);
  bool deleteMonitorOverride(std::string_view barName, std::string_view match);
  bool createDockMonitorOverride(std::string_view match);
  bool renameDockMonitorOverride(std::string_view oldTableName, std::string_view newMatch);
  bool deleteDockMonitorOverride(std::string_view tableName);
  bool deleteCalendarAccountOverride(std::string_view id);
  // A path that starts with kThemeOverridesRoot addresses [values] of theme-overrides.toml: {root, "font.ui"},
  // {root, "dark", "accent"}. setOverride(s), validateOverride, mutateOverrides, clearOverride(s) and hasOverride
  // take it.
  static constexpr std::string_view kThemeOverridesRoot = "theme-overrides";
  bool setOverride(const std::vector<std::string>& path, ConfigOverrideValue value);
  bool setOverride(const std::vector<std::string>& path, ConfigOverrideValue value, bool* changed);
  [[nodiscard]] bool validateOverride(
      const std::vector<std::string>& path, const ConfigOverrideValue& value, std::string* error = nullptr
  );
  bool setOverrides(const std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& overrides);
  bool
  setOverrides(const std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& overrides, bool* changed);
  // Sets and clears in one commit. Callers that both write new keys and retire keys the new shape no
  // longer owns must use this: two separate commits publish an intermediate config that fails schema
  // validation and raises a config-error notification.
  bool mutateOverrides(
      const std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& overrides,
      const std::vector<std::vector<std::string>>& clearPaths, bool* changed,
      std::span<const OverrideStash> stashes = {}
  );
  // Outside values saved under `stash.owner` at `stash.outside` paths (string nodes only), for Restore stashes.
  [[nodiscard]] std::vector<std::pair<std::vector<std::string>, std::string>>
  stashedOutside(const OverrideStash& stash) const;
  // Whether a Save stash of `owner` waits for its Restore, an empty one too.
  [[nodiscard]] bool hasStash(std::string_view owner) const;
  bool clearOverride(const std::vector<std::string>& path);
  // Moves [shell.animation] and [shell.screen_corners] out of the overrides file to the compositor; call it on every
  // compositor settings batch. The first batch sends each non-default value through `set` (key, value). A section goes
  // once a batch shows every value sent for it through `value`; a refusal (`failure` not empty) keeps it, so the next
  // start tries again.
  void moveLegacyCompositorSettings(
      const std::function<std::string(std::string_view key)>& value, std::string_view failure,
      const std::function<void(const std::string& key, const std::string& value)>& set
  );
  // The shell keys accessibility.ui_scale and shell.corner_radius_scale are the only user scale keys; the compositor's
  // appearance.ui_scale and corner_scale mirror them. Call it on every compositor settings batch: on the first one,
  // before the shell's own layer reaches the compositor, a shell key that no config file sets takes the compositor's
  // value, clamped to the shell range. 1 counts only when `customized` says the compositor's settings file holds the key:
  // otherwise it is the default of an older compositor or the mirror an older shell sent, and no choice.
  void seedScalesFromCompositor(
      const std::function<std::string(std::string_view key)>& value,
      const std::function<bool(std::string_view key)>& customized
  );
  // Moves each kLegacyThemeKeys value from the overrides file to theme-overrides.toml, unless that file already sets
  // the key: an empty font becomes "system", a number is clamped to the vocabulary range. One commit, so a second
  // call finds nothing to move.
  void moveLegacyThemeKeys();
  // Moves each kLegacyCompositorThemeKeys value that the compositor's settings or config file sets to
  // theme-overrides.toml, unless that file already sets the key, and clears the settings file's value through `set`
  // (key, ""). Call it on every compositor settings batch; only the first one counts, before a layer of the shell
  // masks the values. A theme key whose built-in or current token value equals the value is skipped. A refused write
  // keeps the compositor values. The saved accent moves unless it equals a theme accent or `shellAccent`, the accent
  // the shell publishes (an earlier shell saved it).
  void moveLegacyCompositorThemeKeys(
      const std::function<std::string(std::string_view key)>& value,
      const std::function<bool(std::string_view key)>& customized,
      const std::function<void(const std::string& key, const std::string& value)>& set, std::string_view shellAccent
  );
  bool clearOverrides(const std::vector<std::vector<std::string>>& paths, bool* changed);

  // Values for the compositor's settings file: key, and text that is empty for its default.
  using CompositorWrites = std::vector<std::pair<std::string, std::string>>;
  // First part of the path of a compositor setting in the change journal; the key is the second.
  static constexpr std::string_view kCompositorRoot = "andromeda";
  // The user's recent changes of settings: each write of the overrides file and of theme-overrides.toml. Who writes
  // to the compositor adds those changes with noteChanges.
  [[nodiscard]] const noctalia::config::ChangeJournal& changeJournal() const noexcept { return m_journal; }
  void noteChanges(std::vector<noctalia::config::SettingChange> changes);
  // Held during writes that are not the user's: a migration, an undo.
  class JournalPause {
  public:
    explicit JournalPause(ConfigService& config)
        : m_config(config), m_before(std::exchange(config.m_journalPaused, true)) {}
    ~JournalPause() { m_config.m_journalPaused = m_before; }
    JournalPause(const JournalPause&) = delete;
    JournalPause& operator=(const JournalPause&) = delete;

  private:
    ConfigService& m_config;
    bool m_before;
  };
  // Takes the change at `index` back, or brings the last one taken back again, and returns what the caller writes to
  // the compositor. nullopt (see lastMutationError): the values no longer fit, nothing changed.
  [[nodiscard]] std::optional<CompositorWrites> undoChange(std::size_t index);
  [[nodiscard]] std::optional<CompositorWrites> redoChange();
  bool renameOverrideTable(const std::vector<std::string>& oldPath, const std::vector<std::string>& newPath);

  // uiScale (accessibility.ui_scale) grows the resolved bar thickness and content scale, and every dock size.
  [[nodiscard]] static BarConfig resolveForOutput(const BarConfig& base, const WaylandOutput& output, float uiScale);
  [[nodiscard]] static DockConfig resolveForOutput(const DockConfig& base, const WaylandOutput& output, float uiScale);

  // Recursively overlays `overlay` onto `base` (tables merge, everything else
  // replaces). Public so `config validate` can reproduce loadAll's merge order.
  static void deepMerge(toml::table& base, const toml::table& overlay);
  // Writes `value` at `path` in a settings table; false when a part of the path is not a table.
  static bool insertValue(toml::table& table, const std::vector<std::string>& path, const ConfigOverrideValue& value);

private:
  void loadAll();
  void loadConfigFiles();
  void applyPendingWatchReload();
  [[nodiscard]] static Config makeDefaultConfig();
  static void
  parseConfigTable(const toml::table& tbl, Config& config, bool logSummary, bool logSchemaDiagnostics = true);
  [[nodiscard]] std::optional<Config> configForOverrides(const toml::table& overrides) const;
  [[nodiscard]] noctalia::config::schema::Diagnostics diagnosticsForOverrides(const toml::table& overrides) const;
  // Rejects a candidate that adds errors compared to the persisted overrides.
  [[nodiscard]] bool
  validateOverrideMutation(const toml::table& candidateOverrides, const OverrideDiagnostics& known = {});
  [[nodiscard]] bool overridePathEffectiveInTable(
      const std::vector<std::string>& path, const toml::table& overrides, const Config* parsedWith = nullptr
  ) const;
  [[nodiscard]] std::size_t overridePreserveDepthForPath(const std::vector<std::string>& path) const;
  // A capsule_group override replaces the whole array, so clearing a lane override can restore a
  // config-file lane whose group token the override no longer defines. Rewrites the affected
  // arrays in `candidate` so every referenced group resolves again.
  void reconcileCapsuleGroupOverrides(toml::table& candidate) const;
  struct ThemeOverridesEdit {
    std::filesystem::path path;
    std::string text;
    std::vector<noctalia::config::SettingChange> changes;
    bool changed = false;
  };
  // theme-overrides.toml after a mutation of kThemeOverridesRoot paths, read fresh. nullopt (m_lastMutationError
  // set): the file does not parse, or the edit adds a value the theme loader ignores.
  [[nodiscard]] std::optional<ThemeOverridesEdit> editThemeOverrides(
      const std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& sets,
      const std::vector<std::vector<std::string>>& clears
  );
  // Queues editThemeOverrides' changed text; does not reload. A failed write reports and reloads from disk.
  void writeThemeOverrides(ThemeOverridesEdit edit);
  void loadThemeOverridesTable();
  // Starts the copy of a version 2 layout beside the overrides file when it is not there yet, and saves `next` once
  // it landed. False: there is nothing to copy.
  bool copyOldDesktopWidgets(const DesktopWidgetsConfig& next);
  bool m_copyingWidgets = false;
  DesktopWidgetsConfig m_widgetsAfterCopy;
  // A write of the overrides file landed or failed.
  void overridesWritten(const std::filesystem::path& path, const std::string& text, bool ok);
  bool m_overridesUnwritten = false;
  // What m_overridesTable changes in the persisted table.
  [[nodiscard]] std::vector<noctalia::config::SettingChange> overrideChanges() const;
  void saveChangeJournal();
  [[nodiscard]] std::optional<CompositorWrites>
  applyJournal(const std::vector<noctalia::config::SettingChange>& writes, noctalia::config::ChangeJournal previous);
  // Validates `next`, persists it, and reloads. `changed` reports whether anything moved.
  bool commitOverrideTable(toml::table next, bool* changed, const OverrideDiagnostics& known = {});
  void setupWatch();
  // Reconciles watches for [include]d files: watches the parent dir of
  // every loaded file plus every directory named in an [include].files list, and
  // drops watches no longer needed. Safe no-op when hot reload is disabled.
  void refreshIncludeWatches();
  void fireReloadCallbacks();
  void loadOverridesFromFile();
  // A config problem kept as location + text rather than one pre-joined string:
  // the on-screen notification puts the location in its title and the text in
  // its body. `message` is "<dotted.path>: <problem>" and never carries a location.
  struct ConfigProblem {
    noctalia::config::schema::SourceOrigin origin;
    std::string message;

    [[nodiscard]] bool empty() const { return message.empty(); }
    // Single-line form for logs and the settings status banner.
    [[nodiscard]] std::string flatten(std::string_view baseDir) const { return origin.prefixedShort(baseDir, message); }
    [[nodiscard]] static ConfigProblem from(const noctalia::config::schema::Diagnostics::Entry& entry) {
      return ConfigProblem{entry.origin, entry.path + ": " + entry.message};
    }
  };

  void setConfigParseError(ConfigProblem problem);
  void updateLegacyConfigIssues(noctalia::config::LegacyConfigIssues issues);
  void notifyLegacyConfigIssues();
  // Validates m_overridesTable against the persisted table and writes it; restores the persisted
  // table on failure.
  bool writeOverridesToFile(const OverrideDiagnostics& known = {});
  void extractWallpaperFromOverrides();
  void extractWallpaperFromTable(const toml::table& table);
  void syncWallpaperFavoritesToOverridesTable();
  [[nodiscard]] bool hasConfiguredWallpaper() const;
  [[nodiscard]] std::string firstRunWallpaperPath() const;

  Config m_config;
  ConfigChangeSet m_lastChange;

  std::shared_ptr<const toml::table> m_configTable;

  // Hand-authored config directory: all *.toml merged alphabetically.
  std::string m_configDir;

  // App-writable settings file (state dir): lives outside config dir so it
  // can still be written when the config dir is read-only (e.g. NixOS).
  std::string m_overridesPath;
  // App-owned UI/runtime state. This is not a config layer and is never
  // deep-merged into Config.
  StateStore m_stateStore;
  bool m_stateSaveFailing = false; // told once: state is saved often, and by itself
  noctalia::config::ChangeJournal m_journal;
  bool m_journalPaused = false;
  // Marker file (state dir): its existence means onboarding has been completed
  // or dismissed. Single canonical signal for the setup wizard.
  std::string m_setupMarkerPath;
  // The marker on disk or queued for the background writer.
  [[nodiscard]] bool setupMarkerPresent() const;
  toml::table m_overridesTable;
  std::optional<std::string> m_themeOverridesText; // theme-overrides.toml as of the last load
  toml::table m_themeOverridesTable;               // its parse, for hasOverride
  [[nodiscard]] const std::optional<std::string>& themeOverridesInEffect() const; // none in safe mode
  std::vector<std::string> m_savedPlugins;
  toml::table m_persistedOverridesTable;
  std::unordered_set<std::string> m_configFileBarNames;
  std::unordered_map<std::string, std::unordered_set<std::string>> m_configFileMonitorOverrideNames;
  std::unordered_set<std::string> m_configFileDockMonitorOverrideNames;
  std::unordered_set<std::string> m_configFileCalendarAccountNames;
  std::string m_defaultWallpaperPath;
  std::string m_lastWallpaperPath;
  std::unordered_map<std::string, std::string> m_monitorWallpaperPaths;
  std::vector<WallpaperFavorite> m_wallpaperFavorites;
  mutable std::unordered_map<std::string, bool> m_effectiveOverrideCache;

  enum class ScaleSeed : std::uint8_t { Pending, Done };
  ScaleSeed m_scaleSeed = ScaleSeed::Pending;
  // Whether the loaded config (files and overrides) sets each shell scale key.
  struct ScaleKeysSet {
    bool uiScale = true;
    bool cornerScale = true;
  };
  ScaleKeysSet m_scaleKeysSet;

  enum class LegacyCompositorMove : std::uint8_t { NotStarted, Waiting, Finished };
  struct LegacyCompositorSection {
    std::string_view name;
    std::vector<std::pair<std::string, std::string>> (*settings)(const toml::table& root);
    LegacyCompositorMove move = LegacyCompositorMove::NotStarted;
    std::vector<std::pair<std::string, std::string>> sent;
  };
  std::array<LegacyCompositorSection, 2> m_legacyCompositorSections{{
      {"animation", &noctalia::config::legacyShellAnimationSettings},
      {"screen_corners", &noctalia::config::legacyShellScreenCornersSettings},
  }};
  enum class CompositorThemeKeyMove : std::uint8_t { Pending, Done };
  CompositorThemeKeyMove m_compositorThemeKeyMove = CompositorThemeKeyMove::Pending;

  ConfigProblem m_overridesParseError;
  ConfigProblem m_pendingError;             // parse error from initial load, notified once the manager is wired up
  uint32_t m_configErrorNotificationId = 0; // ID of the active config-error notification, 0 if none
  uint32_t m_saveFailedNotificationId = 0;
  std::vector<std::pair<std::weak_ptr<const void>, std::function<void()>>> m_saveFailedCallbacks;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  noctalia::config::LegacyConfigIssues m_legacyConfigIssues;
  std::string m_loggedLegacyIssueFingerprint;
  bool m_legacyReminderPending = false;
  Timer m_legacyReminderTimer;
  NotificationManager* m_notificationManager = nullptr;

  DirectoryWatcher* m_dirs = nullptr;
  // Watch events are coalesced into one reload after a short quiet period.
  Timer m_watchReloadTimer;
  // Overrides reloads the config too, so it ranks above Config.
  enum class WatchReload : std::uint8_t { None, Config, Overrides };
  WatchReload m_pendingWatchReload = WatchReload::None;
  // Which file names in a watched directory matter, and what their change reloads.
  using WatchMatch = std::function<WatchReload(std::string_view name)>;
  DirectoryWatcher::WatchId watchDirectory(const std::filesystem::path& dir, WatchMatch match);
  void onWatchedChange(WatchReload reload);
  // overrides.toml holds a hand edit (or a save in progress) that the debounced watch reload has not applied.
  [[nodiscard]] bool overridesUnsettled() const;
  // Every public overrides.toml mutation calls it first. While the file is unsettled it queues `mutation`, which
  // then runs after the watch reload, on top of the settled file (theme-engine STORES.md I2), and returns true.
  bool deferWhileOverridesUnsettled(std::function<void()> mutation);
  std::vector<std::function<void()>> m_deferredMutations;
  void decideThemeMode(ThemeMode mode, ThemeMode before);
  std::function<void(bool adopted)> m_themeModeDecided;
  // The config dir and the overrides dir.
  std::vector<DirectoryWatcher::WatchId> m_watches;
  // The overrides file: a symlink to it moves its writes to the target's directory. Loaded *.toml files are
  // followed by m_includeDirWatches.
  std::optional<FileWatcher> m_files;
  // Directories that hold [include]d files: canonical path -> watch; any *.toml change there is a config change.
  std::unordered_map<std::string, DirectoryWatcher::WatchId> m_includeDirWatches;
  // Set by the last loadAll(): every file pulled in (root + included) and every
  // directory named in an [include].files list. Drives refreshIncludeWatches().
  std::vector<std::filesystem::path> m_includeLoadedFiles;
  std::vector<std::filesystem::path> m_includeDirs;

  // Overrides text in effect (last write or last load): the watcher ignores an event while the file holds it.
  std::optional<std::string> m_appliedOverridesContent;
  // What the file is known to hold.
  std::optional<std::string> m_overridesOnDisk;
  std::string m_lastMutationError;
  int m_wallpaperBatchDepth = 0;
  bool m_wallpaperBatchDirty = false;

  ChangeCallback m_wallpaperChangeCallback;
  struct ReloadSubscriber {
    ReloadCallback callback;
    std::string label;
  };
  std::deque<ReloadSubscriber> m_reloadCallbacks; // a deque: a callback may add another while it runs
  TokenSource m_tokenSource;
};
