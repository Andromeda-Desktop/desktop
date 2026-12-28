#include "shell/settings/settings_provider.h"

#include "compositors/settings_writes.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "shell/panel/panel_manager.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_places.h"
#include "shell/settings/settings_search.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <chrono>

namespace {

  constexpr Logger kLog("launcher-settings");
  constexpr std::string_view kEntry = "entry:";
  constexpr std::string_view kChoice = "choice:";
  // A held arrow key or a drag commits this often at most; each commit reloads the config.
  constexpr std::chrono::milliseconds kLevelCommitDelay{80};
  // After the launcher has opened and before most people type: building the list of settings takes longer than a search
  // may.
  constexpr std::chrono::milliseconds kWarmUpDelay{120};

  void show(settings::SettingEntry& entry, const std::variant<double, std::string>& value) {
    std::visit([&entry](const auto& v) { settings::showQuickSetting(entry, v); }, value);
  }

  settings::SettingWrite writeFor(const settings::SettingEntry& entry, const std::variant<double, std::string>& value) {
    return std::visit([&entry](const auto& v) { return settings::quickSettingWrite(entry, v); }, value);
  }

  // Settings the open launcher is built from: its layout, scale and language.
  bool reshapesLauncher(const settings::SettingEntry& entry) {
    constexpr auto kFine = std::to_array<std::string_view>({
        "shell.launcher.auto_paste", "shell.launcher.emoji_skin_tone", "shell.launcher.fetch_exchange_rates",
        "shell.launcher.providers.", "shell.launcher.sort_by_usage", "shell.launcher.track_usage",
    });
    constexpr auto kReshaping = std::to_array<std::string_view>({
        "accessibility.text_scale", "accessibility.ui_scale", "shell.corner_radius_scale", "shell.desktop_layout",
        "shell.lang", "shell.launcher.", "shell.panel.launcher_",
    });
    const std::string key = settings::settingEntryKey(entry);
    const auto names = [&key](std::string_view prefix) { return key.starts_with(prefix); };
    return std::ranges::any_of(kReshaping, names) && std::ranges::none_of(kFine, names);
  }

} // namespace

std::optional<LauncherControl> launcher::settingControl(const settings::SettingEntry& entry) {
  using Kind = settings::QuickSetting::Kind;
  const auto quick = settings::quickSetting(entry);
  const bool closes = quick.has_value() && reshapesLauncher(entry);
  if (!quick.has_value() || (closes && quick->kind == Kind::Level)) {
    return std::nullopt;
  }
  return LauncherControl{
      .kind = quick->kind == Kind::Switch ? LauncherControl::Kind::Switch
          : quick->kind == Kind::Level    ? LauncherControl::Kind::Level
                                          : LauncherControl::Kind::Choice,
      .on = quick->on, .value = quick->value, .minValue = quick->minValue, .maxValue = quick->maxValue,
      .step = quick->step, .text = quick->text, .closes = closes
  };
}

std::string SettingsProvider::displayName() const { return i18n::tr("launcher.browser.actions.settings"); }

namespace {
  LauncherResult pageResult(const settings::SettingsPage& page, double score) {
    return {
        .id = std::string(page.id),
        .title = i18n::tr(settings::settingsPageLabelKey(page)),
        .subtitle = i18n::tr("launcher.browser.actions.settings") + " · "
            + i18n::tr(settings::settingsPageGroupLabelKey(page.group)),
        .glyphName = std::string(page.glyph),
        .score = score,
    };
  }

  // A row its page draws by hand: it opens in the window.
  LauncherResult placeResult(const settings::SettingsPlace& place, double score) {
    const auto& page = *settings::settingsPageFromId(place.part);
    return {
        .id = settings::settingsPlaceId(place),
        .title = settings::settingsPlaceTitle(place),
        .subtitle = i18n::tr("launcher.browser.actions.settings") + " · " + i18n::tr(settings::settingsPageLabelKey(page)),
        .glyphName = std::string(page.glyph),
        .score = score,
    };
  }

  LauncherResult entryResult(const settings::SettingEntry& entry, bool changeable, double score) {
    const auto& page = settings::settingsPageForEntry(entry);
    const std::string pageTitle = i18n::tr(settings::settingsPageLabelKey(page));
    auto control = changeable ? launcher::settingControl(entry) : std::nullopt;
    return {
        .id = std::string(kEntry) + settings::settingEntryKey(entry),
        .title = entry.title,
        .subtitle = control.has_value() ? pageTitle : i18n::tr("launcher.browser.actions.settings") + " · " + pageTitle,
        .glyphName = std::string(page.glyph),
        .score = score,
        .control = std::move(control),
    };
  }
} // namespace

std::vector<LauncherResult> launcher::settingsResults(
    const std::vector<settings::SettingEntry>& registry, const Config& config, std::string_view text, bool changeable
) {
  std::vector<LauncherResult> results;
  const auto query = settings::normalizedSettingQuery(text);
  for (const auto& page : settings::settingsPages()) {
    // A subpage is a page of its own here; "Your changes" is only a button.
    if (!page.listed && page.parent.empty()) {
      continue;
    }
    const std::string title = i18n::tr(settings::settingsPageLabelKey(page));
    const auto name = settings::normalizedSettingQuery(title);
    if (name.contains(query) || page.id.contains(query)) {
      const bool exact = name == query || page.id == query;
      const bool prefix = name.starts_with(query) || page.id.starts_with(query);
      results.push_back(pageResult(page, exact ? 1700.0 : prefix ? 1550.0 : 5.0));
    }
  }
  if (!query.empty()) {
    for (const auto& [place, rank] : settings::matchPlaces(text)) {
      if (!place->label.empty()) {
        results.push_back(placeResult(*place, rank == 0 ? 1600.0 : rank == 1 ? 1300.0 : 5.0 - rank));
      } else if (
          const auto& page = *settings::settingsPageFromId(place->part);
          (page.listed || !page.parent.empty()) && !std::ranges::contains(results, page.id, &LauncherResult::id)
      ) {
        // A part of a page with several is found under its own name.
        results.push_back(place->part == page.id ? pageResult(page, 1.0) : placeResult(*place, 1.0));
      }
    }
    for (const auto& hit : settings::matchSettings(registry, config, text)) {
      if (results.size() >= 50) {
        break;
      }
      // A row that stands for several bars opens the window, where the bar is chosen.
      results.push_back(entryResult(
          *hit.entry, changeable && hit.bars.size() < 2,
          hit.rank == 0 ? 1600.0 : hit.rank == 1 ? 1300.0 : 5.0 - hit.rank
      ));
    }
  }
  return results;
}

void SettingsProvider::buildRegistry() const {
  m_registry = settings::buildSettingsRegistry(
      m_config.config(), nullptr, nullptr, m_hooks.environment ? m_hooks.environment() : settings::RegistryEnvironment{}
  );
  for (auto& entry : m_registry) {
    if (const auto it = m_shown.find(settings::settingEntryKey(entry)); it != m_shown.end()) {
      show(entry, it->second);
    }
  }
}

std::vector<LauncherResult> SettingsProvider::query(std::string_view text) const {
  if (m_registry.empty() && !text.empty()) {
    buildRegistry();
  }
  return launcher::settingsResults(
      m_registry, m_config.config(), StringUtils::trim(text), static_cast<bool>(m_hooks.write)
  );
}

std::optional<LauncherResult> SettingsProvider::resultById(const std::string& id) const {
  if (const auto* place = settings::settingsPlaceFromId(id); place != nullptr) {
    return placeResult(*place, 0.0);
  }
  if (!id.starts_with(kEntry)) {
    return resultWithId(launcher::settingsResults({}, m_config.config(), {}, false), id);
  }
  if (m_registry.empty()) {
    buildRegistry();
  }
  const settings::SettingEntry* entry = entryFor({.id = id});
  return entry == nullptr ? std::nullopt : std::optional(entryResult(*entry, static_cast<bool>(m_hooks.write), 0.0));
}

void SettingsProvider::onLauncherOpened() {
  m_warmUp.start(kWarmUpDelay, [this] {
    if (m_registry.empty()) {
      buildRegistry();
    }
  });
}

void SettingsProvider::reset() {
  m_warmUp.stop();
  std::optional<settings::SettingWrite> last;
  std::string key;
  if (m_level.has_value() && m_levelCommit.active() && m_shown.contains(m_level->key)) {
    // The launcher closed on a level that moved a moment ago.
    key = m_level->key;
    if (const auto entry = std::ranges::find(m_registry, key, settings::settingEntryKey); entry != m_registry.end()) {
      last = writeFor(*entry, m_shown.at(key));
    }
  }
  m_levelCommit.stop();
  m_level.reset();
  m_shown.clear();
  m_registry = std::vector<settings::SettingEntry>(); // clear() would keep the buffer
  if (last.has_value()) {
    send(*std::move(last), key, key);
  }
}

settings::SettingEntry* SettingsProvider::entryFor(const LauncherResult& result) const {
  if (!result.id.starts_with(kEntry)) {
    return nullptr;
  }
  const auto key = std::string_view(result.id).substr(kEntry.size());
  const auto it = std::ranges::find_if(m_registry, [&](const auto& entry) {
    return (!entry.visibleWhen || entry.visibleWhen(m_config.config())) && settings::settingEntryKey(entry) == key;
  });
  return it == m_registry.end() ? nullptr : &*it;
}

bool SettingsProvider::customized(const settings::SettingEntry& entry) const {
  const auto environment = m_hooks.environment ? m_hooks.environment() : settings::RegistryEnvironment{};
  return settings::settingEntryHasEffectiveOverride(entry, m_config, environment.compositorSettings);
}

bool SettingsProvider::activate(const LauncherResult& result) {
  std::string target = result.id;
  // The window learns the compositor's settings only after it opens, so it cannot find such a row yet: open its page.
  if (const auto* entry = entryFor(result); entry != nullptr && settings::compositorSettingKey(entry->path).has_value()) {
    target = std::string(settings::settingsPageForEntry(*entry).id);
  }
  // The launcher closes before the deferred open runs, so the token for an open window is minted from the pick now.
  m_panels.openWindowFromInput(true, m_panels.settingsWindowOpen(), [panels = &m_panels, target](std::string token) {
    DeferredCall::callLater([panels, target, token = std::move(token)] {
      panels->openSettingsWindow(target, false, token);
    });
  });
  return true;
}

std::vector<LauncherAction> SettingsProvider::actions(const LauncherResult& result) const {
  LauncherAction window{.id = "window", .title = i18n::tr("launcher.actions.open-in-settings"), .glyph = "settings"};
  const auto* entry = result.control.has_value() ? entryFor(result) : nullptr;
  if (entry == nullptr) {
    window.id = "open";
    return {std::move(window)};
  }
  LauncherAction first{.id = "open", .title = i18n::tr("launcher.actions.change"), .glyph = "adjustments"};
  if (const auto* toggle = std::get_if<settings::ToggleSetting>(&entry->control)) {
    first.title = i18n::tr(toggle->checked ? "launcher.actions.turn-off" : "launcher.actions.turn-on");
    first.glyph = toggle->checked ? "toggle-left" : "toggle-right";
  } else if (const auto* select = std::get_if<settings::SelectSetting>(&entry->control)) {
    first.title = entry->title;
    for (const auto& option : select->options) {
      first.children.push_back({.id = std::string(kChoice) + option.value, .title = option.label,
                                .checked = option.value == select->selectedValue});
    }
  }
  std::vector<LauncherAction> out;
  out.push_back(std::move(first));
  out.push_back(std::move(window));
  if (customized(*entry)) {
    out.push_back({.id = "reset", .title = i18n::tr("launcher.actions.reset-setting"), .glyph = "arrow-back-up"});
  }
  return out;
}

LauncherActionOutcome SettingsProvider::runAction(const LauncherResult& result, std::string_view actionId) {
  if (actionId == "window") {
    return activate(result) ? LauncherActionOutcome::Close : LauncherActionOutcome::Ignored;
  }
  auto* entry = entryFor(result);
  if (entry == nullptr || !m_hooks.write) {
    return LauncherActionOutcome::Ignored;
  }
  if (actionId == "reset") {
    sendReset(*entry);
    return LauncherActionOutcome::Stay; // the rows refresh when the default is back
  }
  if (!actionId.starts_with(kChoice)) {
    return LauncherActionOutcome::Ignored;
  }
  change(*entry, std::string(actionId.substr(kChoice.size())));
  return result.control.has_value() && result.control->closes ? LauncherActionOutcome::Close
                                                              : LauncherActionOutcome::Refresh;
}

std::optional<LauncherControl> SettingsProvider::control(const LauncherResult& result) const {
  const auto* entry = entryFor(result);
  return entry == nullptr ? std::nullopt : launcher::settingControl(*entry);
}

bool SettingsProvider::setControl(const LauncherResult& result, double value) {
  auto* entry = entryFor(result);
  const auto now = entry == nullptr ? std::nullopt : launcher::settingControl(*entry);
  if (!now.has_value() || !m_hooks.write || now->kind == LauncherControl::Kind::Choice) {
    return false;
  }
  if (now->kind == LauncherControl::Kind::Switch) {
    change(*entry, value);
    return true;
  }
  const std::string key = settings::settingEntryKey(*entry);
  if (!m_level.has_value() || m_level->key != key) {
    m_level = Level{.key = key, .before = now->value, .customized = customized(*entry)};
  }
  settings::showQuickSetting(*entry, value);
  m_shown[key] = value;
  if (!m_levelCommit.active()) {
    m_levelCommit.start(kLevelCommitDelay, [this] { commitLevel(); });
  }
  return true;
}

void SettingsProvider::endControl(const LauncherResult& result, bool keep) {
  if (!m_level.has_value()) {
    return;
  }
  const Level level = *std::exchange(m_level, std::nullopt);
  auto* entry = entryFor(result);
  if (entry == nullptr || settings::settingEntryKey(*entry) != level.key || !m_shown.contains(level.key)) {
    return;
  }
  m_levelCommit.stop();
  if (keep || level.customized) {
    change(*entry, keep ? m_shown.at(level.key) : Value{level.before});
    return;
  }
  settings::showQuickSetting(*entry, level.before);
  sendReset(*entry);
}

void SettingsProvider::change(settings::SettingEntry& entry, Value value) {
  const std::string key = settings::settingEntryKey(entry);
  show(entry, value);
  m_shown.insert_or_assign(key, std::move(value));
  sendLater(entry, writeFor(entry, m_shown.at(key)));
}

void SettingsProvider::commitLevel() {
  const auto entry = !m_level.has_value()
      ? m_registry.end() : std::ranges::find(m_registry, m_level->key, settings::settingEntryKey);
  if (entry != m_registry.end() && m_shown.contains(m_level->key)) {
    send(writeFor(*entry, m_shown.at(m_level->key)), m_level->key, entry->title);
  }
}

void SettingsProvider::sendReset(const settings::SettingEntry& entry) {
  m_shown.erase(settings::settingEntryKey(entry));
  sendLater(entry, settings::quickSettingReset(entry));
}

void SettingsProvider::sendLater(const settings::SettingEntry& entry, settings::SettingWrite write) {
  DeferredCall::callLaterIfAlive(
      m_alive, [this, key = settings::settingEntryKey(entry), title = entry.title, write = std::move(write)]() mutable {
        send(std::move(write), std::move(key), std::move(title));
      }
  );
}

// By value: the write reloads the config, which asks this provider again and may replace what a reference names.
void SettingsProvider::send(settings::SettingWrite write, std::string key, std::string title) {
  if (!m_hooks.write(std::move(write))) {
    kLog.warn("{} was not changed", key);
    m_shown.erase(key);
    if (m_hooks.failed) {
      m_hooks.failed(title);
    }
  }
  if (!m_registry.empty()) {
    // Here and not in query(): the build does not fit a query's time budget. One change can move other rows.
    buildRegistry();
    if (m_changed) {
      m_changed();
    }
  }
}

void SettingsProvider::onCompositorSettings(const std::string& failure) {
  if (m_registry.empty()) {
    return;
  }
  if (!failure.empty()) {
    kLog.warn("the compositor refused a setting: {}", failure);
    for (const auto& entry : m_registry) {
      if (settings::compositorSettingKey(entry.path).has_value()
          && m_shown.erase(settings::settingEntryKey(entry)) > 0 && m_hooks.failed) {
        m_hooks.failed(entry.title);
      }
    }
  }
  buildRegistry();
  if (m_changed) {
    m_changed();
  }
}
