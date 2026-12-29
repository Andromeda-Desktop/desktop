#include "config/config_service.h"

#include "config/keybind_defaults.h"
#include "config/setup_settings.h"
#include "config/shadow_settings.h"
#include "config/safe_layer.h"

#include "config/accessibility_settings.h"
#include "config/atomic_file.h"
#include "config/config_export.h"
#include "config/config_merge.h"
#include "config/config_migrations.h"
#include "config/config_validate.h"
#include "config/feature_settings.h"
#include "config/schema/config_schema.h"
#include "config/schema/config_sections.h"
#include "config/schema/engine.h"
#include "config/schema/ranges.h"
#include "config/theme_settings.h"
#include "core/build_info.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/scoped_timer.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "protocols/async_file_writer.h"
#include "protocols/setup_layer.h"
#include "theme_files/theme_store.h"
#include "util/file_utils.h"
#include "util/string_utils.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iomanip>
#include <optional>
#include <ranges>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace schema = andromeda::config::schema;

namespace {

  constexpr std::chrono::milliseconds kWatchReloadDebounce{150};

  constexpr Logger kLog("config");

  struct ConfigSetArgs {
    std::string_view path;
    std::string_view value;
  };

  using OverrideSets = std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>;

  // The leaves of a config-set delta under theme-overrides; false on a value no theme key takes (an array).
  bool collectThemeOverrideSets(const toml::table& table, std::vector<std::string>& path, OverrideSets& out) {
    for (const auto& [key, node] : table) {
      path.emplace_back(key.str());
      bool ok = true;
      if (const auto* sub = node.as_table()) {
        ok = collectThemeOverrideSets(*sub, path, out);
      } else if (const auto text = node.value_exact<std::string>()) {
        out.emplace_back(path, *text);
      } else if (const auto integer = node.value_exact<std::int64_t>()) {
        out.emplace_back(path, *integer);
      } else if (const auto number = node.value_exact<double>()) {
        out.emplace_back(path, *number);
      } else if (const auto flag = node.value_exact<bool>()) {
        out.emplace_back(path, *flag);
      } else {
        ok = false;
      }
      path.pop_back();
      if (!ok) {
        return false;
      }
    }
    return true;
  }

  // Splits config-set's "<path> <value>" without unquoting either half: both are TOML, so a quoted
  // key such as plugin_settings."author/plugin" must reach the parser with its quotes. The path
  // ends at the first whitespace outside a TOML string.
  std::optional<ConfigSetArgs> splitConfigSetArgs(std::string_view args) {
    args = StringUtils::trimLeftView(args);
    char quote = '\0';
    std::size_t end = 0;
    for (; end < args.size(); ++end) {
      const char ch = args[end];
      if (quote != '\0') {
        if (quote == '"' && ch == '\\') {
          ++end;
        } else if (ch == quote) {
          quote = '\0';
        }
      } else if (ch == '"' || ch == '\'') {
        quote = ch;
      } else if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
        break;
      }
    }
    if (quote != '\0') {
      return std::nullopt;
    }
    const std::string_view value = StringUtils::trimRightView(StringUtils::trimLeftView(args.substr(end)));
    if (end == 0 || value.empty()) {
      return std::nullopt;
    }
    return ConfigSetArgs{.path = args.substr(0, end), .value = value};
  }

  constexpr std::string_view kMigrationReminderOwner = "config_migration_reminders";
  constexpr std::string_view kMigrationReminderKey = "last_notification";
  struct MigrationReminderState {
    std::int64_t epochSeconds = 0;
    std::string issueFingerprint;
  };

  std::optional<MigrationReminderState> parseMigrationReminderState(std::string_view value) {
    const std::size_t separator = value.find('\n');
    if (separator == std::string_view::npos) {
      return std::nullopt;
    }

    std::int64_t epochSeconds = 0;
    const std::string_view encodedEpoch = value.substr(0, separator);
    const auto [end, error] =
        std::from_chars(encodedEpoch.data(), encodedEpoch.data() + encodedEpoch.size(), epochSeconds);
    if (error != std::errc{} || end != encodedEpoch.data() + encodedEpoch.size() || epochSeconds < 0) {
      return std::nullopt;
    }
    return MigrationReminderState{
        .epochSeconds = epochSeconds,
        .issueFingerprint = std::string(value.substr(separator + 1)),
    };
  }

  std::int64_t currentEpochSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
  }

  std::vector<std::string> readStringArray(const toml::node& node) {
    std::vector<std::string> result;
    if (const auto* arr = node.as_array()) {
      for (const auto& item : *arr) {
        if (const auto* str = item.as_string()) {
          result.push_back(str->get());
        }
      }
    }
    return result;
  }

  void restoreInvalidComponents(
      Config& candidate, const Config& active, const andromeda::config::schema::Diagnostics& diagnostics
  ) {
    for (const auto& entry : diagnostics.entries) {
      if (entry.severity != andromeda::config::schema::Diagnostics::Severity::Error
          || entry.recoveryScope != andromeda::config::schema::Diagnostics::RecoveryScope::Component) {
        continue;
      }
      const auto restores = [&](const auto* feature) {
        return feature->restore != nullptr && feature->restore(candidate, active, entry.ownerPath);
      };
      // The first feature that knows the path puts it back.
      (void)std::ranges::any_of(andromeda::config::featureSettings(), restores);
    }
  }

  std::vector<std::filesystem::path> sortedConfigTomlFiles(std::string_view configDir) {
    std::vector<std::filesystem::path> files;
    if (configDir.empty()) {
      return files;
    }

    std::error_code ec;
    if (!std::filesystem::is_directory(configDir, ec) || ec) {
      return files;
    }
    for (const auto& entry : std::filesystem::directory_iterator(configDir, ec)) {
      // As sortedTomlInDir: a link that loops or leads into a closed folder must not keep the shell from starting.
      std::error_code typeEc;
      if (entry.is_regular_file(typeEc) && entry.path().extension() == ".toml") {
        files.push_back(entry.path());
      }
    }
    std::ranges::sort(files);
    return files;
  }

  // A queued overrides write wins over the disk: the file lands a moment after setOverride returns.
  bool configFileExists(const std::filesystem::path& path) {
    return andromeda::pendingFileText(path).has_value() || std::filesystem::exists(path);
  }

  toml::table parseConfigFile(const std::filesystem::path& path) {
    if (auto pending = andromeda::pendingFileText(path)) {
      return toml::parse(*pending, path.string());
    }
    return toml::parse_file(path.string());
  }

  std::string readTextFile(const std::filesystem::path& path, std::string* error = nullptr) {
    if (auto pending = andromeda::pendingFileText(path)) {
      if (error != nullptr) {
        error->clear();
      }
      return std::move(*pending);
    }
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
      if (error != nullptr) {
        *error = "open failed";
      }
      return {};
    }

    std::ostringstream out;
    out << in.rdbuf();
    if (!in.good() && !in.eof()) {
      if (error != nullptr) {
        *error = "read failed";
      }
      return {};
    }
    if (error != nullptr) {
      error->clear();
    }
    return out.str();
  }

  // Returns once every file write queued so far has landed or failed.
  void waitForFileWrites() {
    const auto landed = std::make_shared<std::promise<void>>();
    andromeda::runFileOpAsync([landed] {
      landed->set_value();
      return true;
    });
    landed->get_future().wait();
  }

  std::string formatToml(const toml::table& table) {
    std::ostringstream out;
    out << toml::toml_formatter{
        table, toml::toml_formatter::default_flags & ~toml::format_flags::allow_literal_strings
    };
    return out.str();
  }

  std::string utcTimestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    gmtime_r(&tt, &tm);

    std::ostringstream out;
    out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
    return out.str();
  }

  std::string relativeTo(const std::filesystem::path& path, const std::filesystem::path& base) {
    const auto relative = path.lexically_relative(base);
    if (!relative.empty()) {
      return relative.string();
    }
    return path.filename().string();
  }

  // `withSystem` adds the $XDG_CONFIG_DIRS layer under the user files.
  std::optional<toml::table> mergeUserConfigSources(
      std::string_view configDir, std::string_view settingsPath, bool withSystem, std::string* error
  ) {
    const auto systemDirs =
        withSystem ? andromeda::config::systemConfigDirs(configDir) : std::vector<std::filesystem::path>{};
    auto mergeResult = andromeda::config::mergeConfigWithIncludes(configDir, systemDirs);
    toml::table merged = std::move(mergeResult.merged);
    if (!mergeResult.firstError.empty()) {
      const std::string located = mergeResult.firstErrorOrigin.prefixed(mergeResult.firstError);
      if (error != nullptr) {
        *error = located;
        return std::nullopt;
      }
      kLog.warn("skipping config error in merged user config export: {}", located);
    }

    if (!settingsPath.empty() && configFileExists(std::filesystem::path(std::string(settingsPath)))) {
      const std::filesystem::path settingsFile{std::string(settingsPath)};
      try {
        toml::table sidecar = parseConfigFile(settingsFile);
        andromeda::config::ConfigOriginIndex origins;
        origins.record(settingsFile, sidecar);
        schema::Diagnostics migrationDiag;
        const auto storedVersion = andromeda::config::storedConfigVersion(sidecar, migrationDiag);
        if (storedVersion.has_value()) {
          (void)andromeda::config::applyPendingConfigMigrations(sidecar, merged, *storedVersion, migrationDiag);
        }
        origins.annotate(migrationDiag);
        for (const auto& entry : migrationDiag.entries) {
          if (entry.severity == schema::Diagnostics::Severity::Error) {
            if (error != nullptr) {
              *error = entry.describe();
            }
            return std::nullopt;
          }
          kLog.warn("{}", entry.describe());
        }
        ConfigService::deepMerge(merged, sidecar);
      } catch (const toml::parse_error& e) {
        if (error != nullptr) {
          *error = andromeda::config::parseErrorOrigin(e, settingsFile).prefixed(e.description());
          return std::nullopt;
        }
        kLog.warn("skipping parse error in merged user config export {}: {}", settingsPath, e.description());
      }
    }

    if (error != nullptr) {
      error->clear();
    }
    return merged;
  }

} // namespace

void ConfigService::replayChanges(const toml::table& base, const toml::table& ours, toml::table& onto) {
  using View = toml::node_view<const toml::node>;
  for (const auto& [key, was] : base) {
    if (ours.contains(key)) {
      continue;
    }
    if (auto* theirs = onto.get_as<toml::table>(key); theirs != nullptr && was.is_table()) {
      replayChanges(*was.as_table(), toml::table{}, *theirs);
      if (!theirs->empty()) {
        continue;
      }
    }
    onto.erase(key);
  }
  for (const auto& [key, is] : ours) {
    const toml::node* was = base.get(key);
    if (View{was} == View{&is}) {
      continue;
    }
    const toml::table* table = is.as_table();
    const toml::table* before = was != nullptr ? was->as_table() : nullptr;
    if (auto* theirs = onto.get_as<toml::table>(key); theirs != nullptr && table != nullptr) {
      replayChanges(before != nullptr ? *before : toml::table{}, *table, *theirs);
    } else if (table != nullptr && before != nullptr) {
      // They removed the table: only what changed in it comes back.
      toml::table changed;
      replayChanges(*before, *table, changed);
      if (!changed.empty()) {
        onto.insert_or_assign(key, std::move(changed));
      }
    } else {
      onto.insert_or_assign(key, is);
    }
  }
}

bool ConfigService::replayRefused(const GuardedFile::State& before, toml::table& onto) {
  try {
    const toml::table base = before.text.has_value() ? toml::parse(*before.text) : toml::table{};
    replayChanges(base, toml::parse(*before.refused), onto);
  } catch (const toml::parse_error& e) {
    kLog.warn("the change of a refused write does not parse: {}", e.description());
    return false;
  }
  return true;
}

std::string resolveOverridesPath(const std::string& stateDir) {
  if (const std::filesystem::path trial = setup_layer::trialFile("state/shell/overrides.toml"); !trial.empty()) {
    return trial.string();
  }
  const std::filesystem::path dir(stateDir);
  const std::filesystem::path path = dir / "overrides.toml";
  const std::filesystem::path legacy = dir / "settings.toml";
  std::error_code ec;
  if (std::filesystem::exists(path, ec) || !std::filesystem::exists(legacy, ec)) {
    return path.string();
  }
  std::filesystem::rename(legacy, path, ec);
  if (ec) {
    kLog.warn("cannot rename {} to {}: {}", legacy.string(), path.string(), ec.message());
    return legacy.string();
  }
  kLog.info("renamed {} to {}", legacy.string(), path.string());
  return path.string();
}

// ── Lifecycle ────────────────────────────────────────────────────────────────

std::function<void()> ConfigService::watchStoredState() {
  std::vector<std::function<void()>> announce;
  for (const auto& state : m_storedState) {
    announce.push_back(state->watchChanges());
  }
  return [announce = std::move(announce)] {
    for (const auto& one : announce) {
      one();
    }
  };
}

bool ConfigService::stateEditable(std::function<void()> replay) {
  return !deferWhileOverridesUnsettled(std::move(replay)) && !m_overridesPath.empty();
}

toml::table& ConfigService::storedStateTable(std::string_view key) {
  return *andromeda::config::ensureTable(m_overridesTable, key);
}

ThemeMode ConfigService::writtenThemeMode() const { return m_unloadedThemeMode.value_or(themeSettings(m_config).mode); }

bool ConfigService::saveStoredState(std::optional<ThemeMode> themeMode) {
  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return false;
  }
  if (themeMode.has_value()) {
    m_unloadedThemeMode = themeMode;
  }
  return true;
}

void ConfigService::reloadForStoredState() {
  loadAll();
  fireReloadCallbacks();
}

ConfigService::ConfigService(DirectoryWatcher* dirs) : m_dirs(dirs) {
  for (const andromeda::config::FeatureSettings* feature : andromeda::config::featureSettings()) {
    if (feature->makeState != nullptr) {
      m_storedState.push_back(feature->makeState(*this));
    }
  }
  if (m_dirs != nullptr) {
    m_files.emplace(*m_dirs);
  }
  const std::string& scratch = safe_layer::layer().scratch;
  m_configDir = scratch.empty() ? FileUtils::configDir() : scratch;

  // Create the state dir eagerly so override writes don't
  // race with directory creation later.
  if (auto dir = scratch.empty() ? FileUtils::userStateDir() : scratch + "/settings"; !dir.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    m_overridesPath = resolveOverridesPath(dir);
    // Written by the shell alone: with the histories, which safe mode sets aside.
    m_stateStore.setPath((scratch.empty() ? FileUtils::stateDir() : dir) + "/state.toml");
    m_stateStore.setSavedCallback([this, alive = std::weak_ptr<int>(m_alive), path = m_stateStore.path()](bool ok) {
      if (alive.expired()) {
        return;
      }
      if (!ok && !m_stateSaveFailing) {
        notifySaveFailed(path);
      }
      m_stateSaveFailing = !ok;
    });
    m_setupMarkerPath = dir + "/.setup-complete";
  }

  loadOverridesFromFile();
  m_stateStore.load();
  m_journal.load(m_stateStore.ownerTable(andromeda::config::kChangeJournalOwner), andromeda::config::wallClockMs());
  loadAll();
  setupWatch();
}

ConfigService::~ConfigService() {
  if (m_dirs != nullptr) {
    for (const auto id : m_watches) {
      m_dirs->unwatch(id);
    }
    for (const auto& [dir, id] : m_includeDirWatches) {
      m_dirs->unwatch(id);
    }
  }
  // A queued write can still find a hand edit, and no main loop is left to hear of it.
  if (andromeda::pendingFileText(m_overridesPath)
      || andromeda::pendingFileText(noctalia::theme::themeOverridesPath())) {
    waitForFileWrites();
  }
  if (m_themeOverridesFile->refused()) {
    (void)readThemeOverrides(); // puts the change on top of the file
  }
  // Changes of a refused write, and mutations queued behind an unsettled hand edit, still reach the file: on top of
  // it as it is now, with nobody left to notify.
  if (!m_deferredMutations.empty() || m_overridesFile->refused()) {
    m_dirs = nullptr;
    m_reloadCallbacks.clear();
    for (const auto& state : m_storedState) {
      state->dropCallbacks();
    }
    m_themeModeDecided = {};
    m_tokenSource = {};
    m_notices = {};
    loadOverridesFromFile();
    for (const auto& mutation : std::exchange(m_deferredMutations, {})) {
      mutation();
    }
  }
}

// ── Public interface ─────────────────────────────────────────────────────────

void ConfigService::addReloadCallback(ReloadReads reads, ReloadCallback callback, std::string_view label) {
  m_reloadCallbacks.push_back({std::move(reads), std::move(callback), std::string(label)});
}

void ConfigService::setNotices(ConfigNotices notices) {
  m_notices = std::move(notices);
  if (m_notices.show && !m_pendingError.empty()) {
    ConfigProblem pendingError = std::move(m_pendingError);
    m_pendingError = {};
    DeferredCall::callLaterIfAlive(m_alive, [this, pendingError = std::move(pendingError)] mutable {
      if (!m_notices.show) {
        m_pendingError = std::move(pendingError);
        return;
      }
      setConfigParseError(std::move(pendingError));
    });
  }
  if (m_notices.show && m_legacyReminderPending) {
    DeferredCall::callLaterIfAlive(m_alive, [this] { notifyLegacyConfigIssues(); });
  }
}

void ConfigService::notifySaveFailed(const std::filesystem::path& path) {
  kLog.warn("save failed: {}", path.string());
  std::erase_if(m_saveFailedCallbacks, [](const auto& entry) { return entry.first.expired(); });
  for (const auto& [owner, callback] : m_saveFailedCallbacks) {
    callback();
  }
  if (!m_notices.show) {
    return;
  }
  if (m_saveFailedNotificationId != 0) {
    m_notices.close(m_saveFailedNotificationId);
  }
  m_saveFailedNotificationId = m_notices.show({
      .title = i18n::tr("notifications.internal.save-failed-title"),
      .body = i18n::tr("notifications.internal.save-failed-body", "path", path.string()),
      .critical = true,
  });
}

void ConfigService::addSaveFailedCallback(std::weak_ptr<const void> owner, std::function<void()> callback) {
  std::erase_if(m_saveFailedCallbacks, [](const auto& entry) { return entry.first.expired(); });
  m_saveFailedCallbacks.emplace_back(std::move(owner), std::move(callback));
}

void ConfigService::forceReload() {
  const auto announceState = watchStoredState();

  loadAll();

  announceState();
  fireReloadCallbacks();
}

float ConfigService::uiScale() const { return accessibilitySettings(m_config).uiScale; }

void ConfigService::reloadAllSections() {
  loadAll();
  m_lastChange = ConfigChangeSet{};
  fireReloadCallbacks();
}

void ConfigService::fireReloadCallbacks() {
  // One added during this walk has read the new config already.
  const std::size_t subscribers = m_reloadCallbacks.size();
  // A reload inside a callback replaces m_lastChange; this walk keeps asking about its own.
  const ConfigChangeSet change = m_lastChange;
  m_lastChange.before.reset(); // the old config lives no longer than the walk
  if (!noctalia::profiling::enabled()) {
    for (std::size_t i = 0; i < subscribers; ++i) {
      if (m_reloadCallbacks[i].reads(change)) {
        m_reloadCallbacks[i].callback();
      }
    }
    return;
  }

  {
    std::string changed;
    for (const std::string_view key : change.features.changedKeys()) {
      changed += changed.empty() ? "" : ", ";
      changed += key;
    }
    kLog.info("reload: changed sections = [{}]", changed.empty() ? "none" : changed);
  }

  noctalia::profiling::StopWatch total;
  std::size_t ran = 0;
  for (std::size_t i = 0; i < subscribers; ++i) {
    const auto& sub = m_reloadCallbacks[i];
    if (!sub.reads(change)) {
      continue;
    }
    ++ran;
    noctalia::profiling::StopWatch one;
    sub.callback();
    const double ms = one.elapsedMs();
    if (ms >= 0.5) {
      kLog.info("reload[{}]: {:.1F} ms", sub.label.empty() ? std::format("#{}", i) : sub.label, ms);
    }
  }
  kLog.info("reload: {} of {} subscribers ran, {:.1F} ms", ran, subscribers, total.elapsedMs());
}

bool ConfigService::setupPending() const {
  // Single canonical signal: the marker file. If we have no state dir we cannot
  // persist completion, so never show the wizard (it would loop forever).
  return !m_setupMarkerPath.empty() && !setupMarkerPresent();
}

bool ConfigService::shouldRunSetupWizard() const { return setupSettings(m_config).wizardEnabled && setupPending(); }

ShadowStyle ConfigService::shadowStyle() const { return shadowSettings(m_config); }

bool ConfigService::setupMarkerPresent() const { return configFileExists(m_setupMarkerPath); }

std::optional<bool> ConfigService::stateBool(std::string_view owner, std::string_view key) const {
  return m_stateStore.boolValue(owner, key);
}

bool ConfigService::setStateBool(std::string_view owner, std::string_view key, bool value) {
  return m_stateStore.setBool(owner, key, value);
}

bool ConfigService::stateOwnerValid(std::string_view owner) const { return m_stateStore.ownerValid(owner); }

bool ConfigService::stateContains(std::string_view owner, std::string_view key) const {
  return m_stateStore.contains(owner, key);
}

std::optional<std::vector<std::string>>
ConfigService::stateStringArray(std::string_view owner, std::string_view key) const {
  return m_stateStore.stringArrayValue(owner, key);
}

bool ConfigService::setStateStringArray(
    std::string_view owner, std::string_view key, const std::vector<std::string>& value
) {
  return m_stateStore.setStringArray(owner, key, value);
}

std::optional<std::string> ConfigService::stateString(std::string_view owner, std::string_view key) const {
  return m_stateStore.stringValue(owner, key);
}

bool ConfigService::setStateString(std::string_view owner, std::string_view key, std::string_view value) {
  return m_stateStore.setString(owner, key, value);
}

bool ConfigService::clearStateOwner(std::string_view owner) { return m_stateStore.clearOwner(owner); }

std::string ConfigService::buildSupportReport(toml::table system) const {
  toml::table root;

  toml::table report;
  report.insert_or_assign("format_version", std::int64_t{1});
  report.insert_or_assign("generated_by", "andromeda-shell");
  report.insert_or_assign("generated_at_utc", utcTimestamp());
  report.insert_or_assign("andromeda_version", std::string(noctalia::build_info::version()));
  report.insert_or_assign("git_revision", std::string(noctalia::build_info::revision()));
  root.insert_or_assign("report", std::move(report));

  root.insert_or_assign("system", std::move(system));

  toml::table paths;
  paths.insert_or_assign("config_dir", m_configDir);
  paths.insert_or_assign("settings_path", m_overridesPath);
  paths.insert_or_assign("state_path", m_stateStore.path().string());
  root.insert_or_assign("paths", std::move(paths));

  toml::table merged;
  toml::array sources;
  const auto configFiles = sortedConfigTomlFiles(m_configDir);
  for (std::size_t i = 0; i < configFiles.size(); ++i) {
    const auto& path = configFiles[i];

    toml::table source;
    source.insert_or_assign("kind", "declarative");
    source.insert_or_assign("load_order", static_cast<std::int64_t>(i));
    source.insert_or_assign("relative_path", relativeTo(path, m_configDir));
    source.insert_or_assign("path", path.string());

    std::string readError;
    source.insert_or_assign("content", readTextFile(path, &readError));
    if (!readError.empty()) {
      source.insert_or_assign("read_error", readError);
    } else {
      try {
        auto table = toml::parse_file(path.string());
        deepMerge(merged, table);
      } catch (const toml::parse_error& e) {
        source.insert_or_assign("parse_error", e.what());
      }
    }

    sources.push_back(std::move(source));
  }
  root.insert_or_assign("config_sources", std::move(sources));

  toml::table state;
  state.insert_or_assign("kind", "state");
  state.insert_or_assign("relative_path", std::filesystem::path(m_overridesPath).filename().string());
  state.insert_or_assign("path", m_overridesPath);

  const bool settingsExists = !m_overridesPath.empty() && configFileExists(m_overridesPath);
  state.insert_or_assign("exists", settingsExists);
  if (settingsExists) {
    std::string readError;
    state.insert_or_assign("content", readTextFile(m_overridesPath, &readError));
    if (!readError.empty()) {
      state.insert_or_assign("read_error", readError);
    } else {
      try {
        auto table = parseConfigFile(m_overridesPath);
        deepMerge(merged, table);
      } catch (const toml::parse_error& e) {
        state.insert_or_assign("parse_error", e.what());
      }
    }
  } else {
    state.insert_or_assign("content", "");
  }
  root.insert_or_assign("state_settings", std::move(state));

  toml::table mergedConfig;
  mergedConfig.insert_or_assign("content", formatToml(merged));
  root.insert_or_assign("merged_config", std::move(mergedConfig));

  return formatToml(root) + "\n";
}

std::string ConfigService::buildMergedUserConfig() const {
  return buildMergedUserConfigFromSources(m_configDir, m_overridesPath);
}

std::string ConfigService::buildEffectiveConfig() const { return formatToml(*m_configTable) + "\n"; }

std::string ConfigService::buildMergedUserConfigFromSources(
    std::string_view configDir, std::string_view settingsPath, std::string* error
) {
  const auto merged = mergeUserConfigSources(configDir, settingsPath, false, error);
  if (!merged.has_value()) {
    return {};
  }
  toml::table normalized = *merged;
  normalized.erase(andromeda::config::kConfigVersionKey);
  andromeda::config::LegacyConfigIssues issues;
  andromeda::config::normalizeLegacyConfig(normalized, issues);
  return formatToml(normalized) + "\n";
}

std::string ConfigService::buildEffectiveConfigFromSources(
    std::string_view configDir, std::string_view settingsPath, std::string* error
) {
  const auto merged = mergeUserConfigSources(configDir, settingsPath, true, error);
  if (!merged.has_value()) {
    return {};
  }

  toml::table normalized = *merged;
  normalized.erase(andromeda::config::kConfigVersionKey);
  andromeda::config::LegacyConfigIssues issues;
  andromeda::config::normalizeLegacyConfig(normalized, issues);

  Config config;
  if (normalized.empty()) {
    config = makeDefaultConfig();
  } else {
    try {
      parseConfigTable(normalized, config, false, false);
    } catch (const std::exception& e) {
      if (error != nullptr) {
        *error = e.what();
      }
      return {};
    }
  }

  if (error != nullptr) {
    error->clear();
  }
  return formatToml(config_export::serialize(config)) + "\n";
}

Config ConfigService::makeDefaultConfig() {
  Config config;
  schema::Diagnostics diag;
  andromeda::config::resolveFeatures(config, toml::table{}, diag);
  andromeda::config::amendForFeatures(config);
  return config;
}

DirectoryWatcher::WatchId ConfigService::watchDirectory(const std::filesystem::path& dir, WatchMatch match) {
  using Event = DirectoryWatcher::Event;
  return m_dirs->watch(dir, [this, match = std::move(match)](Event event, const std::string& name,
                                                            const std::string& newName) {
    switch (event) {
    // Completed writes, moves, creates (dotfile managers create symlinks) and removals. In-progress writes (Changed)
    // are skipped; the debounce covers the steps of a multi-step save.
    case Event::Written:
    case Event::MovedIn:
    case Event::Created:
    case Event::Deleted:
      onWatchedChange(match(name));
      break;
    case Event::Renamed:
      onWatchedChange(std::max(match(name), match(newName)));
      break;
    // Gone: a directory moved away sends no Deleted for its files. Overflow also comes when it is back.
    case Event::Gone:
    case Event::Overflow:
      onWatchedChange(WatchReload::Config);
      onWatchedChange(WatchReload::Overrides);
      break;
    case Event::Changed:
      break;
    }
  }, DirectoryWatcher::Follow::Path);
}

bool ConfigService::overridesUnsettled() const {
  return m_dirs != nullptr
      && !m_overridesPath.empty()
      && readTextFile(m_overridesPath) != m_appliedOverridesContent.value_or("");
}

bool ConfigService::deferWhileOverridesUnsettled(std::function<void()> mutation) {
  if (!overridesUnsettled()) {
    return false;
  }
  m_deferredMutations.push_back(std::move(mutation));
  reloadOverridesWhenSettled();
  return true;
}

void ConfigService::reloadOverridesWhenSettled() {
  m_pendingWatchReload = WatchReload::Overrides;
  m_watchReloadTimer.start(kWatchReloadDebounce, [this] { applyPendingWatchReload(); });
}

void ConfigService::onWatchedChange(WatchReload reload) {
  if (reload == WatchReload::Overrides && m_appliedOverridesContent
      && readTextFile(m_overridesPath) == *m_appliedOverridesContent) {
    reload = WatchReload::None;
  }
  if (reload == WatchReload::None) {
    return;
  }

  // Editors save in several steps (truncate then write, rename the old file away then write the
  // new one, write a temp file then rename it over). Reload once the burst settles so a half-saved
  // or briefly missing file is never applied.
  m_pendingWatchReload = std::max(m_pendingWatchReload, reload);
  m_watchReloadTimer.start(kWatchReloadDebounce, [this] { applyPendingWatchReload(); });
}

void ConfigService::applyPendingWatchReload() {
  const WatchReload reload = std::exchange(m_pendingWatchReload, WatchReload::None);
  if (reload == WatchReload::None) {
    return;
  }

  const auto announceState = watchStoredState();

  if (reload == WatchReload::Overrides) {
    kLog.info("reloading {}", m_overridesPath);
    loadOverridesFromFile();
  }

  kLog.info("config changed, reloading");
  loadAll();
  announceState();
  fireReloadCallbacks();
  std::vector<std::shared_ptr<void>> held;
  for (const auto& state : m_storedState) {
    held.push_back(state->holdAnnouncements());
  }
  for (const auto& mutation : std::exchange(m_deferredMutations, {})) {
    mutation();
  }
}

// ── Private helpers ──────────────────────────────────────────────────────────

void ConfigService::setupWatch() {
  if (m_configDir.empty() || m_dirs == nullptr) {
    return;
  }

  std::error_code ec;
  std::filesystem::create_directories(m_configDir, ec);

  const auto configWatch = watchDirectory(m_configDir, [](std::string_view name) {
    return name.ends_with(".toml") ? WatchReload::Config : WatchReload::None;
  });
  if (configWatch < 0) {
    kLog.warn("cannot watch {}, hot reload disabled", m_configDir);
    return;
  }
  m_watches.push_back(configWatch);
  kLog.debug("watching {} for changes", m_configDir);

  // Also watch the state dir for overrides file edits (external writes).
  if (!m_overridesPath.empty()) {
    const std::filesystem::path overrides(m_overridesPath);
    const auto overridesWatch =
        watchDirectory(overrides.parent_path(), [name = overrides.filename().string()](std::string_view changed) {
          return changed == name ? WatchReload::Overrides : WatchReload::None;
        });
    if (overridesWatch < 0) {
      kLog.warn("cannot watch {}, overrides reload disabled", overrides.parent_path().string());
    } else {
      m_watches.push_back(overridesWatch);
    }

    // Follows the file if it is or becomes a symlink.
    m_files->watch(overrides, [this] { onWatchedChange(WatchReload::Overrides); },
                   FileWatcher::WatchTrigger::WriteCompleted);
  }

  // An import or undo swaps the `current` link here (protocol/setup_layer.h); the folder exists before the first one.
  if (const std::filesystem::path setup = setup_layer::file("shell"); !setup.empty()) {
    const std::filesystem::path setups = setup.parent_path().parent_path();
    std::filesystem::create_directories(setups, ec);
    const auto setupsWatch = watchDirectory(setups, [](std::string_view name) {
      return name == "current" ? WatchReload::Config : WatchReload::None;
    });
    if (setupsWatch < 0) {
      kLog.warn("cannot watch {}, an import applies after a restart", setups.string());
    } else {
      m_watches.push_back(setupsWatch);
    }
  }

  // The ctor's first loadAll() ran before the watches existed, so establish the
  // initial [include] directory watches now.
  refreshIncludeWatches();
}

void ConfigService::refreshIncludeWatches() {
  if (m_dirs == nullptr || m_watches.empty()) {
    return;
  }

  const auto canonical = [](const std::filesystem::path& p) {
    std::error_code ec;
    const auto c = std::filesystem::weakly_canonical(p, ec);
    return (ec ? p.lexically_normal() : c).string();
  };

  // Desired = parent dir of every loaded file + every directory named in an
  // [include].files list, minus dirs already covered by the primary watches.
  std::unordered_set<std::string> desired;
  for (const auto& file : m_includeLoadedFiles) {
    auto dir = canonical(file.parent_path());
    if (!dir.empty()) {
      desired.insert(std::move(dir));
    }
  }
  for (const auto& dir : m_includeDirs) {
    auto canon = canonical(dir);
    if (!canon.empty()) {
      desired.insert(std::move(canon));
    }
  }
  if (!m_configDir.empty()) {
    desired.erase(canonical(std::filesystem::path(m_configDir)));
  }
  if (!m_overridesPath.empty()) {
    desired.erase(canonical(std::filesystem::path(m_overridesPath).parent_path()));
  }

  // Drop watches no longer wanted.
  for (auto it = m_includeDirWatches.begin(); it != m_includeDirWatches.end();) {
    if (!desired.contains(it->first)) {
      m_dirs->unwatch(it->second);
      it = m_includeDirWatches.erase(it);
    } else {
      ++it;
    }
  }

  // Add newly wanted watches.
  for (const auto& dir : desired) {
    if (m_includeDirWatches.contains(dir)) {
      continue;
    }
    const auto id = watchDirectory(dir, [](std::string_view name) {
      return name.ends_with(".toml") ? WatchReload::Config : WatchReload::None;
    });
    if (id >= 0) {
      m_includeDirWatches.emplace(dir, id);
      kLog.debug("watching include directory {}", dir);
    }
  }
}

void ConfigService::loadOverridesFromFile() {
  // A queued write's text, else the disk. Asked once: the writer may finish the write at any moment.
  std::optional<std::string> text = andromeda::pendingFileText(m_overridesPath);
  const bool fromDisk = !m_overridesPath.empty() && !text.has_value();
  std::string readError;
  if (fromDisk && std::filesystem::exists(m_overridesPath)) {
    text = readTextFile(m_overridesPath, &readError);
  }
  const bool exists = text.has_value();
  if (exists) {
    kLog.info("loading {}", m_overridesPath);
  }
  const GuardedFile::State before = fromDisk ? m_overridesFile->seen(text) : GuardedFile::State{};

  m_overridesTable = toml::table{};
  m_overridesParseError = {};
  // The file is what counts from here.
  m_overridesUnwritten = false;
  m_appliedOverridesContent = text;

  if (exists) {
    try {
      // parse_file names why a file cannot be read.
      m_overridesTable = readError.empty() ? toml::parse(*text, m_overridesPath) : toml::parse_file(m_overridesPath);
    } catch (const toml::parse_error& e) {
      auto origin = andromeda::config::parseErrorOrigin(e, std::filesystem::path(m_overridesPath));
      kLog.warn("{}", origin.prefixed(e.description()));
      m_overridesParseError = ConfigProblem{std::move(origin), std::string(e.description())};
      m_overridesTable = toml::table{};
      if (before.refused) {
        kLog.warn("{} does not parse; the change made here is not saved", m_overridesPath);
      }
      // The stored state stays, as loadAll() keeps the last good config.
      return;
    }
  }
  m_persistedOverridesTable = m_overridesTable;
  if (before.refused) {
    replayUnsavedChanges(before);
  }
  for (const auto& state : m_storedState) {
    if (exists || !m_overridesTable.empty()) {
      state->read(m_overridesTable);
    } else {
      state->clear();
    }
  }
}

void ConfigService::replayUnsavedChanges(const GuardedFile::State& before) {
  if (!replayRefused(before, m_overridesTable) || m_overridesTable == m_persistedOverridesTable) {
    return;
  }
  // The history holds the change already.
  const JournalPause pause(*this);
  if (!writeOverridesToFile()) {
    kLog.warn("{}: the change made here is not saved: {}", m_overridesPath, m_lastMutationError);
  }
}

void ConfigService::setConfigParseError(ConfigProblem problem) {
  if (problem.empty()) {
    // Dismiss any previous config-error notification.
    if (m_notices.show && m_configErrorNotificationId != 0) {
      m_notices.close(m_configErrorNotificationId);
      m_configErrorNotificationId = 0;
    }
    m_pendingError = {};
    return;
  }

  if (!m_notices.show) {
    m_pendingError = std::move(problem);
    return;
  }

  if (m_configErrorNotificationId != 0) {
    m_notices.close(m_configErrorNotificationId);
  }
  // Title carries the location so the body has room for the whole message; with
  // no location to show, the title says what kind of problem this is instead.
  const bool located = problem.origin.valid();
  std::string title = located ? problem.origin.shortFormat(m_configDir) : std::string("Config error");
  std::string body = located ? "Error: " + problem.message : std::move(problem.message);
  // The tap opens the file the error is in.
  m_configErrorNotificationId = m_notices.show({
      .title = std::move(title),
      .body = std::move(body),
      .file = located ? problem.origin.file : std::string{},
      .critical = true,
  });
}

void ConfigService::updateLegacyConfigIssues(andromeda::config::LegacyConfigIssues issues) {
  std::ranges::sort(issues, [](const auto& lhs, const auto& rhs) {
    return std::tie(lhs.migrationVersion, lhs.path) < std::tie(rhs.migrationVersion, rhs.path);
  });
  issues.erase(
      std::ranges::unique(
          issues, {}, [](const auto& issue) { return std::tie(issue.migrationVersion, issue.path); }
      ).begin(),
      issues.end()
  );

  const std::string fingerprint = andromeda::config::legacyConfigIssueFingerprint(issues);
  if (fingerprint != m_loggedLegacyIssueFingerprint) {
    for (const auto& issue : issues) {
      kLog.warn(
          "{}", issue.origin.prefixed(issue.path + ": " + issue.message + " (source configuration needs updating)")
      );
    }
    m_loggedLegacyIssueFingerprint = fingerprint;
  }
  m_legacyConfigIssues = std::move(issues);

  if (m_legacyConfigIssues.empty()) {
    m_legacyReminderPending = false;
    m_legacyReminderTimer.stop();
    if (m_stateStore.stringValue(kMigrationReminderOwner, kMigrationReminderKey).has_value()) {
      (void)m_stateStore.clearOwner(kMigrationReminderOwner);
    }
    return;
  }

  const std::int64_t now = currentEpochSeconds();
  const auto encodedState = m_stateStore.stringValue(kMigrationReminderOwner, kMigrationReminderKey);
  const auto reminderState = encodedState.has_value() ? parseMigrationReminderState(*encodedState) : std::nullopt;
  const bool hasNewIssues = !reminderState.has_value()
      || andromeda::config::legacyConfigFingerprintHasNewIssues(fingerprint, reminderState->issueFingerprint);
  const bool intervalElapsed = !reminderState.has_value()
      || andromeda::config::legacyConfigReminderIntervalElapsed(now, reminderState->epochSeconds);
  m_legacyReminderPending = hasNewIssues || intervalElapsed;
  if (m_legacyReminderPending) {
    notifyLegacyConfigIssues();
    return;
  }

  const auto elapsed = std::chrono::seconds(now - reminderState->epochSeconds);
  const auto remaining = std::chrono::seconds(andromeda::config::kLegacyConfigReminderIntervalSeconds) - elapsed;
  m_legacyReminderTimer.start(std::chrono::duration_cast<std::chrono::milliseconds>(remaining), [this] {
    m_legacyReminderPending = true;
    notifyLegacyConfigIssues();
  });
}

void ConfigService::notifyLegacyConfigIssues() {
  if (!m_legacyReminderPending || !m_notices.show || m_legacyConfigIssues.empty()) {
    return;
  }

  const auto& issue = m_legacyConfigIssues.front();
  const std::string fingerprint = andromeda::config::legacyConfigIssueFingerprint(m_legacyConfigIssues);
  const std::int64_t now = currentEpochSeconds();
  std::string title = issue.origin.valid() ? issue.origin.shortFormat(m_configDir)
                                           : i18n::tr("notifications.internal.config-migration-title");
  (void)m_notices.show({
      .title = std::move(title),
      .body = i18n::tr("notifications.internal.config-migration-body", "path", issue.path + ": " + issue.message),
      .file = issue.origin.valid() ? issue.origin.file : std::string{},
  });
  (void)m_stateStore.setString(kMigrationReminderOwner, kMigrationReminderKey, std::format("{}\n{}", now, fingerprint));
  m_legacyReminderPending = false;
  m_legacyReminderTimer.start(
      std::chrono::milliseconds(andromeda::config::kLegacyConfigReminderIntervalSeconds * 1000), [this] {
        m_legacyReminderPending = true;
        notifyLegacyConfigIssues();
      }
  );
}

namespace {

  void deepMergeInSection(toml::table& base, const toml::table& overlay, std::string_view section, int depth);

  // For tables inside a feature's table: no key there names a feature.
  void deepMergeInFeature(toml::table& base, const toml::table& overlay) { deepMergeInSection(base, overlay, {}, 2); }

  void deepMergeInSection(toml::table& base, const toml::table& overlay, std::string_view section, int depth) {
    for (const auto& [k, v] : overlay) {
      if (const auto* overlayTbl = v.as_table()) {
        if (auto* baseNode = base.get(k)) {
          if (auto* baseTbl = baseNode->as_table()) {
            const auto it = std::ranges::find_if(
                andromeda::config::featureSettings(),
                [section, depth, key = k.str()](const andromeda::config::FeatureSettings* feature) {
                  return depth == (feature->section.empty() ? 0 : 1)
                      && feature->section == section
                      && andromeda::config::tableKey(*feature) == key
                      && feature->merge != nullptr;
                }
            );
            if (it != andromeda::config::featureSettings().end()) {
              (*it)->merge(*baseTbl, *overlayTbl, &deepMergeInFeature);
              continue;
            }
            deepMergeInSection(*baseTbl, *overlayTbl, depth == 0 ? k.str() : std::string_view{}, depth + 1);
            continue;
          }
        }
      }
      // Tables-over-non-tables, non-tables, and arrays: overlay replaces base wholesale.
      base.insert_or_assign(k, v);
    }
  }

} // namespace

void ConfigService::deepMerge(toml::table& base, const toml::table& overlay) {
  deepMergeInSection(base, overlay, {}, 0);
}

void ConfigService::setTokenSource(TokenSource source) {
  m_tokenSource = std::move(source);
  if (m_tokenSource(m_config, themeOverridesInEffect())) {
    loadConfigFiles();
    m_lastChange = ConfigChangeSet{};
  }
}

const std::optional<std::string>& ConfigService::themeOverridesInEffect() const {
  static const std::optional<std::string> kNone;
  return safe_layer::active() ? kNone : m_themeOverridesText;
}

void ConfigService::loadAll() {
  m_unloadedThemeMode.reset();
  loadConfigFiles();
  if (m_tokenSource && m_tokenSource(m_config, themeOverridesInEffect())) {
    loadConfigFiles();
    m_lastChange = ConfigChangeSet{};
  }
}

void ConfigService::loadConfigFiles() {
  noctalia::profiling::ScopedTimer parseTimer(kLog, "reload: parse (loadAll)");
  m_effectiveOverrideCache.clear();
  loadThemeOverridesTable();

  Config nextConfig;

  const auto systemDirs = safe_layer::layer().scratch.empty() ? andromeda::config::systemConfigDirs(m_configDir)
                                                              : std::vector<std::filesystem::path>{};
  auto mergeResult = andromeda::config::mergeConfigWithIncludes(m_configDir, systemDirs);
  toml::table merged = std::move(mergeResult.merged);
  std::string firstError = std::move(mergeResult.firstError);
  const andromeda::config::schema::SourceOrigin firstErrorOrigin = std::move(mergeResult.firstErrorOrigin);
  m_includeLoadedFiles = std::move(mergeResult.loadedFiles);
  m_includeDirs = std::move(mergeResult.includeDirs);

  // Recorded after the config dir so the sidecar wins, matching the deepMerge below.
  andromeda::config::ConfigOriginIndex origins = std::move(mergeResult.origins);
  if (!m_overridesPath.empty()) {
    origins.record(std::filesystem::path(m_overridesPath), m_overridesTable);
  }

  decltype(m_configFileTables) configFileTables;
  decltype(m_configFileCalendarAccountNames) configFileCalendarAccountNames;
  for (const andromeda::config::FeatureSettings* feature : andromeda::config::featureSettings()) {
    if (feature->overrides.tablesInFiles != nullptr) {
      feature->overrides.tablesInFiles(merged, configFileTables);
    }
  }
  if (auto* calendarTbl = merged["calendar"].as_table()) {
    if (auto* accountTblMap = (*calendarTbl)["account"].as_table()) {
      for (const auto& [accountName, accountNode] : *accountTblMap) {
        if (accountNode.as_table() != nullptr) {
          configFileCalendarAccountNames.insert(std::string(accountName.str()));
        }
      }
    }
  }

  toml::table effectiveOverrides = m_overridesTable;
  schema::Diagnostics migrationDiag;
  ConfigProblem migrationError;
  int storedVersion = andromeda::config::currentConfigVersion();
  int appliedVersion = storedVersion;
  bool sidecarNeedsPersist = false;
  if (!m_overridesTable.empty()) {
    const auto parsedVersion = andromeda::config::storedConfigVersion(effectiveOverrides, migrationDiag);
    if (parsedVersion.has_value()) {
      storedVersion = *parsedVersion;
      appliedVersion =
          andromeda::config::applyPendingConfigMigrations(effectiveOverrides, merged, storedVersion, migrationDiag);
      sidecarNeedsPersist = appliedVersion != storedVersion;
      effectiveOverrides.insert_or_assign(
          andromeda::config::kConfigVersionKey, static_cast<std::int64_t>(appliedVersion)
      );
    }
  }
  origins.annotate(migrationDiag);
  for (const auto& entry : migrationDiag.entries) {
    if (entry.severity == schema::Diagnostics::Severity::Error) {
      if (migrationError.empty()) {
        migrationError = ConfigProblem::from(entry);
      }
    } else {
      kLog.warn("{}", entry.describe());
    }
  }

  // Apply the app-writable overrides overlay last; sidecar wins. Compatibility
  // normalization must see the final effective values to preserve overlay intent.
  // [shell.animation], [shell.screen_corners] and kLegacyThemeKeys in the overrides file wait for
  // moveLegacyCompositorSettings() and moveLegacyThemeKeys(), so they raise no reminder; the persisted sidecar keeps
  // them until then.
  toml::table overlay = effectiveOverrides;
  andromeda::config::eraseLegacyShellAnimation(overlay);
  andromeda::config::eraseLegacyShellScreenCorners(overlay);
  (void)andromeda::config::eraseLegacyThemeKeys(overlay);
  deepMerge(merged, overlay);
  merged.erase(andromeda::config::kConfigVersionKey);
  andromeda::config::LegacyConfigIssues legacyIssues;
  andromeda::config::normalizeLegacyConfig(merged, legacyIssues);
  for (auto& issue : legacyIssues) {
    if (const auto* origin = origins.find(issue.path)) {
      issue.origin = *origin;
    }
  }

  m_scaleKeysSet = {
      .uiScale = static_cast<bool>(merged.at_path("accessibility.ui_scale")),
      .cornerScale = static_cast<bool>(merged.at_path("shell.corner_radius_scale")),
  };
  m_savedPlugins.clear();
  if (const auto* enabled = merged.at_path("plugins.enabled").as_array()) {
    m_savedPlugins = readStringArray(*enabled);
  }
  if (safe_layer::active()) {
    merged = safe_layer::layer().apply(merged);
  }

  if (m_includeLoadedFiles.empty()
      && firstError.empty()
      && m_overridesTable.empty()
      && m_overridesParseError.empty()
      && !safe_layer::active()) {
    kLog.info("no config files found, using defaults");
    m_lastChange = ConfigChangeSet{};
    m_config = makeDefaultConfig();
    m_loaded = true;
    m_configFileTables.clear();
    m_configFileCalendarAccountNames.clear();
    for (const auto& state : m_storedState) {
      state->clear();
    }
    updateLegacyConfigIssues({});
    setConfigParseError({});
    m_configTable = std::make_shared<const toml::table>(config_export::serialize(m_config));
    refreshIncludeWatches();
    return;
  }

  ConfigProblem semanticError = !firstError.empty() ? ConfigProblem{firstErrorOrigin, std::move(firstError)}
      : !m_overridesParseError.empty()              ? m_overridesParseError
                                                    : migrationError;
  ConfigProblem diagnosticError;
  schema::Diagnostics diagnostics;
  if (semanticError.empty()) {
    try {
      diagnostics = andromeda::config::validateMergedConfig(merged, origins);
      std::size_t errorCount = 0;
      for (const auto& entry : diagnostics.entries) {
        if (entry.severity == schema::Diagnostics::Severity::Error) {
          if (entry.recoveryScope == schema::Diagnostics::RecoveryScope::Document) {
            if (semanticError.empty()) {
              semanticError = ConfigProblem::from(entry);
            }
            kLog.warn("{}", entry.describe());
            continue;
          }
          ++errorCount;
          if (diagnosticError.empty()) {
            diagnosticError = ConfigProblem::from(entry);
          }
        }
        kLog.warn("{}", entry.describe());
      }
      if (errorCount > 1) {
        diagnosticError.message += std::format(" (and {} more config errors)", errorCount - 1);
      }
    } catch (const std::exception& e) {
      semanticError = ConfigProblem{{}, e.what()};
      kLog.warn("config validation error: {}", e.what());
    }
  }
  if (semanticError.empty()) {
    try {
      parseConfigTable(merged, nextConfig, true, false);
      restoreInvalidComponents(nextConfig, m_config, diagnostics);
    } catch (const std::exception& e) {
      semanticError = ConfigProblem{{}, e.what()};
      kLog.warn("config parse error: {}", e.what());
    }
  }

  if (semanticError.empty()) {
    m_lastChange = computeConfigChangeSet(m_config, nextConfig);
    if (!m_reloadCallbacks.empty()) {
      m_lastChange.before = std::make_shared<const Config>(std::move(m_config));
      m_lastChange.after = &m_config;
    }
    m_config = std::move(nextConfig);
    m_loaded = true;
    m_configFileTables = std::move(configFileTables);
    m_configFileCalendarAccountNames = std::move(configFileCalendarAccountNames);
    for (const auto& state : m_storedState) {
      state->read(merged);
    }
    updateLegacyConfigIssues(std::move(legacyIssues));

    if (sidecarNeedsPersist && !safe_layer::active()) {
      toml::table previousOverrides = m_overridesTable;
      m_overridesTable = std::move(effectiveOverrides);
      const JournalPause pause(*this);
      if (!writeOverridesToFile()) {
        kLog.warn("failed to persist migrated config overrides to {}", m_overridesPath);
        m_overridesTable = std::move(previousOverrides);
      }
    }
  } else {
    if (!m_loaded) {
      m_lastChange = ConfigChangeSet{};
      m_config = makeDefaultConfig();
      m_loaded = true;
      m_configFileTables.clear();
      m_configFileCalendarAccountNames.clear();
    } else {
      // The running config stays, so no value changed.
      m_lastChange = computeConfigChangeSet(m_config, m_config);
      m_lastChange.before = std::shared_ptr<const Config>(std::shared_ptr<const Config>(), &m_config);
      m_lastChange.after = &m_config;
    }
  }

  // semanticError already absorbed the merge / overrides / migration errors above.
  setConfigParseError(!semanticError.empty() ? std::move(semanticError) : std::move(diagnosticError));

  // Included files may live in subdirectories or absolute paths outside the config
  // dir, and the include set can change on every reload — reconcile their watches.
  refreshIncludeWatches();

  m_configTable = std::make_shared<const toml::table>(config_export::serialize(m_config));
}

void ConfigService::parseConfigTable(
    const toml::table& tbl, Config& config, bool logSummary, bool logSchemaDiagnostics
) {
  // Diagnostics raised by schema-driven sections (e.g. unknown enum values).
  // Flushed to the log below, preserving the legacy warn-and-continue behavior.
  schema::Diagnostics schemaDiag;

  // Every schema-backed section is read through the section registry, so the loader
  // cannot recognize a section that the validator and exporter do not.
  for (const schema::SectionSpec& spec : schema::sections()) {
    const auto* sectionTbl = tbl[spec.name].as_table();
    if (sectionTbl == nullptr) {
      continue;
    }
    try {
      spec.read(*sectionTbl, config, schemaDiag);
    } catch (const std::exception& e) {
      schemaDiag.error(std::string(spec.name), e.what());
      kLog.warn("{}: {}", spec.name, e.what());
    }
  }

  andromeda::config::amendForFeatures(config);

  // Features drop what only the rest of the file shows to be wrong, once the sections are read.
  andromeda::config::resolveFeatures(config, tbl, schemaDiag);

  if (logSummary) {
    for (const andromeda::config::FeatureSettings* feature : andromeda::config::featureSettings()) {
      if (feature->loadSummary != nullptr) {
        kLog.info("{}", feature->loadSummary(config));
      }
    }
  }

  if (logSchemaDiagnostics) {
    for (const auto& entry : schemaDiag.entries) {
      kLog.warn("{}: {}", entry.path, entry.message);
    }
  }
}

bool ConfigService::matchesKeybind(KeybindAction action, std::uint32_t sym, std::uint32_t modifiers) const {
  const auto active = defaultKeybindSet(action);
  return std::ranges::any_of(active, [sym, modifiers](const KeyChord& chord) {
    return keyChordMatches(chord, sym, modifiers);
  });
}

void ConfigService::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::configReload, [this](const std::string&) -> std::string {
    forceReload();
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::configGet, [this](const std::string& args) -> std::string {
    auto tokens = StringUtils::splitShellWords(args);
    if (!tokens || tokens->size() != 1) {
      return "error: expected exactly one argument: <path>\n";
    }
    const auto& path = (*tokens)[0];
    const auto node = m_configTable->at_path(path);
    if (!node) {
      return std::string("error: path not found: ") + path + "\n";
    }
    std::ostringstream oss;
    oss << node << "\n";
    return oss.str();
  });

  ipc.bind(noctalia::cli::msg::configSet, [this](const std::string& args) -> std::string {
    if (overridesUnsettled()) {
      return "error: overrides.toml is being saved; try again\n";
    }
    const auto parsed = splitConfigSetArgs(args);
    if (!parsed) {
      return "error: expected arguments: <path> <value>\n";
    }

    const std::string deltaString = std::format("{}={}", parsed->path, parsed->value);
    toml::table delta;
    toml::table candidateOverrides = m_overridesTable;
    try {
      delta = toml::parse(deltaString);
    } catch (const toml::parse_error& e) {
      return std::format("error: invalid TOML value: {}: {}\n", deltaString, e.description());
    }
    if (const auto* themeDelta = delta.get_as<toml::table>(kThemeOverridesRoot)) {
      std::vector<std::string> path{std::string(kThemeOverridesRoot)};
      OverrideSets sets;
      if (!collectThemeOverrideSets(*themeDelta, path, sets)) {
        return std::format("error: no theme key takes this value: {}\n", deltaString);
      }
      if (!mutateOverrides(sets, {}, nullptr)) {
        return std::format(
            "error: {}\n", m_lastMutationError.empty() ? "failed to write theme overrides" : m_lastMutationError
        );
      }
      return "ok\n";
    }
    deepMerge(candidateOverrides, delta);

    if (candidateOverrides == m_overridesTable) {
      return "ok\n";
    }

    const auto files = readConfigFiles();
    const auto baselineDiagnostics = diagnosticsForOverrides(m_persistedOverridesTable, files);
    const auto candidateDiagnostics = diagnosticsForOverrides(candidateOverrides, files);
    const auto introduced = candidateDiagnostics.introducedDiagnosticsComparedTo(baselineDiagnostics);
    if (!introduced.entries.empty()) {
      std::ostringstream oss;
      oss << "error: ";
      bool first = true;
      for (const auto& entry : introduced.entries) {
        if (!first) {
          oss << "; ";
        }
        first = false;
        oss << entry.describe();
      }
      oss << "\n";
      return oss.str();
    }
    if (!commitOverrideTable(
            std::move(candidateOverrides), nullptr,
            {.baseline = &baselineDiagnostics, .candidate = &candidateDiagnostics, .files = &files}
        )) {
      return std::format(
          "error: {}\n", m_lastMutationError.empty() ? "failed to write config overrides" : m_lastMutationError
      );
    }
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::configUnset, [this](const std::string& args) -> std::string {
    if (overridesUnsettled()) {
      return "error: overrides.toml is being saved; try again\n";
    }
    auto tokens = StringUtils::splitShellWords(args);
    if (!tokens || tokens->size() != 1) {
      return "error: expected exactly one argument: <path>\n";
    }
    if ((*tokens)[0].starts_with(std::string(kThemeOverridesRoot) + ".")) {
      // TOML key syntax, so a dotted theme key ("font.ui") stays one part.
      toml::table probe;
      try {
        probe = toml::parse((*tokens)[0] + " = 0");
      } catch (const toml::parse_error&) {
        return std::format("error: invalid path: {}\n", (*tokens)[0]);
      }
      std::vector<std::string> path;
      for (const toml::table* table = &probe; table != nullptr && table->size() == 1;) {
        const auto& [key, node] = *table->begin();
        path.emplace_back(key.str());
        table = node.as_table();
      }
      if (!hasOverride(path)) {
        return std::format("error: path not found: {}\n", (*tokens)[0]);
      }
      if (!mutateOverrides({}, {path}, nullptr)) {
        return std::format(
            "error: {}\n", m_lastMutationError.empty() ? "failed to write theme overrides" : m_lastMutationError
        );
      }
      return "ok\n";
    }
    if (!m_configTable->at_path((*tokens)[0])) {
      return std::format("error: path not found: {}\n", (*tokens)[0]);
    }
    std::vector<std::string> path;
    for (const auto part : std::views::split(std::string_view((*tokens)[0]), '.')) {
      path.emplace_back(part.begin(), part.end());
    }
    if (std::ranges::any_of(path, &std::string::empty)) {
      return std::format("error: invalid path: {}\n", (*tokens)[0]);
    }
    bool changed = false;
    if (!mutateOverrides({}, {path}, &changed)) {
      return std::format(
          "error: {}\n", m_lastMutationError.empty() ? "failed to write config overrides" : m_lastMutationError
      );
    }
    return "ok\n";
  });
}
