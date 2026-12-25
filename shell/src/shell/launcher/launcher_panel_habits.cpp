#include "compositors/settings_control.h"
#include "launcher/clipboard_provider.h"
#include "launcher/command_provider.h"
#include "launcher/launcher_actions.h"
#include "launcher/quicklink_provider.h"
#include "launcher/snippet_provider.h"
#include "launcher/web_links.h"
#include "shell/launcher/launcher_panel.h"
#include "shell/launcher/launcher_panel_detail.h"
#include "shell/settings/shortcut_actions.h"

// A nickname or a key for a result, from its Ctrl+K list (rulebook 9.14). A nickname is config
// (shell.launcher.nicknames); a key is a compositor shortcut, the same one Settings > Shortcuts shows.

using namespace launcher_detail;

namespace {

  constexpr std::string_view kNickname = "nickname";
  constexpr std::string_view kNicknameRemove = "nickname-remove";
  constexpr std::string_view kNicknameSave = "nickname-save";
  constexpr std::string_view kKey = "key";
  constexpr std::string_view kKeyRemove = "key-remove";
  constexpr std::string_view kKeySave = "key-save";
  constexpr std::string_view kLinkSave = "quicklink-save";
  constexpr std::string_view kSnippetSave = "snippet-save";

  std::string target(const LauncherResult& result) { return result.providerId + ":" + result.id; }

} // namespace

std::string LauncherPanel::shortcutAction(const LauncherResult& result) const {
  if (!result.desktopEntryPath.empty()) {
    const auto& entries = desktopEntries();
    const auto entry = std::ranges::find(entries, result.id, &DesktopEntry::path);
    // The action Settings > Shortcuts writes for an app.
    return entry == entries.end() || entry->id.empty() ? std::string() : "shell:app-launch " + entry->id;
  }
  if (result.providerId == "Commands" && !result.control.has_value()) {
    return result.id;
  }
  // A shortcut's command is one line.
  const bool oneLine = std::ranges::none_of(result.id, [](unsigned char c) { return c < 0x20; });
  return oneLine ? "shell:launcher-run " + result.providerId + " " + result.id : std::string();
}

std::string LauncherPanel::shortcutOf(const std::string& action) const {
  const SettingsControl* compositor = m_compositorKeys ? m_compositorKeys() : nullptr;
  if (compositor == nullptr || action.empty()) {
    return {};
  }
  const auto command = settings::shellCommand(action);
  const auto bind = std::ranges::find_if(compositor->keybinds(), [&](const CompositorKeybind& b) {
    return command.has_value() ? settings::shellCommand(b.action) == command : b.action == action;
  });
  return bind == compositor->keybinds().end() ? std::string() : bind->chord;
}

std::string LauncherPanel::nicknameOf(const LauncherResult& result) const {
  if (m_config != nullptr) {
    for (const auto& [name, to] : m_config->config().shell.launcher.nicknames) {
      if (to == target(result)) {
        return name;
      }
    }
  }
  return {};
}

void LauncherPanel::addHabitActions(const LauncherResult& result, std::vector<LauncherAction>& actions) const {
  const LauncherProvider* provider = providerOf(result);
  if (!m_browserMode || m_config == nullptr || provider == nullptr || !provider->resultById(result.id).has_value()) {
    return;
  }
  std::vector<LauncherAction> own;
  if (result.desktopEntryPath.empty() && launcher_actions::findKey(actions, LauncherActionKey::Pin) == nullptr) {
    // An app is pinned by its own action, into the list that the Start layout and the apps grid share.
    const bool pinned = std::ranges::contains(m_config->config().shell.launcher.favorites, target(result));
    own.push_back({.id = std::string(kFavorite),
                   .title = i18n::tr(pinned ? "launcher.context-menu.unpin" : "launcher.context-menu.pin"),
                   .glyph = pinned ? "pinned-off" : "pin", .key = LauncherActionKey::Pin});
  }
  const std::string nickname = nicknameOf(result);
  own.push_back({.id = std::string(kNickname),
                 .title = nickname.empty() ? i18n::tr("launcher.actions.set-nickname")
                                           : i18n::tr("launcher.actions.change-nickname", "name", nickname),
                 .glyph = "tag"});
  if (!nickname.empty()) {
    own.push_back({.id = std::string(kNicknameRemove), .title = i18n::tr("launcher.actions.remove-nickname", "name", nickname),
                   .glyph = "tag-off"});
  }
  const std::string action = shortcutAction(result);
  if (m_compositorKeys && m_compositorKeys() != nullptr && !action.empty()) {
    const std::string chord = shortcutOf(action);
    own.push_back({.id = std::string(kKey),
                   .title = chord.empty() ? i18n::tr("launcher.actions.set-key")
                                          : i18n::tr("launcher.actions.change-key", "key", launcher::chordText(chord)),
                   .glyph = "keyboard"});
    if (!chord.empty()) {
      own.push_back({.id = std::string(kKeyRemove),
                     .title = i18n::tr("launcher.actions.remove-key", "key", launcher::chordText(chord)),
                     .glyph = "keyboard-off"});
    }
  }
  // Before what ends or deletes the thing.
  const auto at = std::ranges::find_if(actions, [](const LauncherAction& a) { return a.danger; });
  actions.insert(at, std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
}

bool LauncherPanel::isHabit(std::string_view actionId) {
  return actionId == kNickname || actionId == kNicknameRemove || actionId == kKey || actionId == kKeyRemove
      || actionId == QuicklinkProvider::kSaveAction || actionId == SnippetProvider::kSaveAction;
}

bool LauncherPanel::askHabit(std::string_view actionId) {
  const bool nickname = actionId == kNickname;
  const bool link = actionId == QuicklinkProvider::kSaveAction;
  const bool snippet = actionId == SnippetProvider::kSaveAction;
  if ((!nickname && !link && !snippet && actionId != kKey) || !m_actions.open) {
    return false;
  }
  const auto result = actionsResult();
  if (result == m_results.end()) {
    return false;
  }
  showActions(i18n::tr(link           ? "launcher.quicklinks.name-hint"
                           : snippet  ? "launcher.snippets.name-hint"
                           : nickname ? "launcher.actions.nickname-hint"
                                      : "launcher.actions.key-hint",
                       "name", result->title),
              {});
  m_actions.asking = link ? ActionsView::Asking::Quicklink
      : snippet           ? ActionsView::Asking::Snippet
      : nickname          ? ActionsView::Asking::Nickname
                          : ActionsView::Asking::Key;
  filterActions({});
  if (m_actions.asking == ActionsView::Asking::Key) {
    // Until the keys are pressed the compositor reads them, so a shortcut in use does not run.
    m_compositorKeys()->captureChord([this, id = m_actions.resultId](const std::string& chord) {
      if (!m_actions.open || m_actions.asking != ActionsView::Asking::Key || m_actions.resultId != id) {
        return;
      }
      if (chord.empty()) {
        leaveHabit();
        return;
      }
      m_actions.chord = chord;
      filterActions({});
    });
  }
  return true;
}

void LauncherPanel::leaveHabit() {
  if (askingOverGrid()) { // the actions stood in a menu
    closeActionsPane();
    return;
  }
  stopAsking();
  showActions({}, m_actions.root);
}

void LauncherPanel::stopAsking() {
  if (std::exchange(m_actions.asking, ActionsView::Asking::Nothing) == ActionsView::Asking::Key && m_compositorKeys) {
    if (SettingsControl* compositor = m_compositorKeys(); compositor != nullptr && compositor->capturing()) {
      compositor->cancelCapture();
    }
  }
}

std::vector<LauncherAction> LauncherPanel::habitAnswers(const std::string& text) const {
  if (m_actions.asking == ActionsView::Asking::Nickname) {
    const std::string name = SearchBroker::foldedText(text);
    if (name.empty()) {
      return {};
    }
    const auto& nicknames = m_config->config().shell.launcher.nicknames;
    const auto taken = std::ranges::find(nicknames, name, [](const auto& n) { return SearchBroker::foldedText(n.first); });
    std::string other;
    if (taken != nicknames.end() && taken->second != m_actions.providerId + ":" + m_actions.resultId) {
      const std::size_t colon = taken->second.find(':');
      const LauncherProvider* provider = providerOf({.providerId = taken->second.substr(0, colon)});
      const auto now = provider == nullptr || colon == std::string::npos ? std::nullopt
                                                                         : provider->resultById(taken->second.substr(colon + 1));
      other = now.has_value() ? now->title : std::string();
    }
    return {{.id = std::string(kNicknameSave),
             .title = other.empty() ? i18n::tr("launcher.actions.use-nickname", "name", name)
                                    : i18n::tr("launcher.actions.take-nickname", "name", name, "other", other),
             .glyph = "tag"}};
  }
  if (m_actions.asking == ActionsView::Asking::Quicklink) {
    const std::string name = SearchBroker::foldedText(text);
    if (name.empty() || name.contains(' ') || name.contains(':') || name.contains('/')) {
      return {}; // the name ends at the first space
    }
    const auto old = m_config->config().shell.launcher.quicklinks.find(name);
    const bool taken = old != m_config->config().shell.launcher.quicklinks.end() && !old->second.empty();
    return {{.id = std::string(kLinkSave),
             .title = taken ? i18n::tr("launcher.actions.take-nickname", "name", name, "other", launcher::shownUrl(old->second))
                            : i18n::tr("launcher.actions.use-nickname", "name", name),
             .glyph = "bookmark"}};
  }
  if (m_actions.asking == ActionsView::Asking::Snippet) {
    const std::string name = launcher::snippetName(text);
    const SnippetProvider* snippets = snippetProvider();
    if (name.empty() || snippets == nullptr) {
      return {};
    }
    const std::string taken = snippets->taken(name);
    return {{.id = std::string(kSnippetSave),
             .title = taken.empty() ? i18n::tr("launcher.actions.use-nickname", "name", name)
                                    : i18n::tr("launcher.snippets.replace", "name", taken),
             .glyph = "cursor-text"}};
  }
  if (m_actions.chord.empty()) {
    return {};
  }
  const std::string key = launcher::chordText(m_actions.chord);
  std::string other;
  if (const SettingsControl* compositor = m_compositorKeys(); compositor != nullptr) {
    const auto& binds = compositor->keybinds();
    if (const auto bind = std::ranges::find(binds, m_actions.chord, &CompositorKeybind::chord); bind != binds.end()) {
      const auto command = settings::shellCommand(bind->action);
      other = command.has_value() ? settings::shellTitle(*command) : settings::humanize(settings::actionName(bind->action));
    }
  }
  return {{.id = std::string(kKeySave),
           .title = other.empty() ? i18n::tr("launcher.actions.use-key", "key", key)
                                  : i18n::tr("launcher.actions.take-key", "key", key, "other", other),
           .glyph = "keyboard"}};
}

bool LauncherPanel::saveHabit(std::string_view actionId) {
  if (actionId != kNicknameSave && actionId != kNicknameRemove && actionId != kKeySave && actionId != kKeyRemove
      && actionId != kLinkSave && actionId != kSnippetSave) {
    return false;
  }
  const auto it = actionsResult();
  if (it == m_results.end() || m_config == nullptr) {
    return false;
  }
  const LauncherResult result = *it;
  if (actionId == kSnippetSave) {
    // The history keeps only the start of a text in memory: the whole one may come a moment later.
    if (auto* clipboard = dynamic_cast<ClipboardProvider*>(providerOf(result)); clipboard != nullptr) {
      clipboard->withText(result, [this, name = launcher::snippetName(m_ui.input->value())](const std::string& text) {
        SnippetProvider* snippets = snippetProvider();
        if (snippets == nullptr || !snippets->save(name, text)) {
          kLog.warn("this text cannot be a snippet");
        }
      });
    }
  } else if (actionId == kLinkSave) {
    const auto* links = dynamic_cast<const QuicklinkProvider*>(providerOf(result));
    const std::string name = SearchBroker::foldedText(m_ui.input->value());
    if (links == nullptr || !m_config->setOverride({"shell", "launcher", "quicklinks", name}, links->url(result.id))) {
      kLog.warn("the quicklink {} was not saved", Private{name});
    }
  } else if (actionId == kNicknameSave || actionId == kNicknameRemove) {
    const std::string name = actionId == kNicknameSave ? SearchBroker::foldedText(m_ui.input->value()) : std::string();
    // One nickname for a result, one result for a nickname. An empty target turns off one that config.toml sets.
    std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> values;
    std::vector<std::vector<std::string>> clears;
    for (const auto& [old, to] : m_config->config().shell.launcher.nicknames) {
      if (old != name && (to == target(result) || SearchBroker::foldedText(old) == name)) {
        std::vector<std::string> path{"shell", "launcher", "nicknames", old};
        if (m_config->hasOverride(path)) {
          clears.push_back(std::move(path));
        } else {
          values.emplace_back(std::move(path), std::string());
        }
      }
    }
    if (!name.empty()) {
      values.emplace_back(std::vector<std::string>{"shell", "launcher", "nicknames", name}, target(result));
    }
    if (!m_config->mutateOverrides(values, clears, nullptr)) {
      kLog.warn("the nickname of {} was not saved", Private{result.id});
    }
  } else if (SettingsControl* compositor = m_compositorKeys ? m_compositorKeys() : nullptr; compositor != nullptr) {
    const std::string action = shortcutAction(result);
    const std::string old = shortcutOf(action);
    const std::string chord = actionId == kKeySave ? m_actions.chord : std::string();
    compositor->commitBatch([&] {
      if (!old.empty() && old != chord) {
        compositor->bind(old, "none");
      }
      if (!chord.empty() && old != chord) {
        compositor->bind(chord, action);
      }
    });
  }
  kLog.debug("launcher {} for {}", actionId, Private{target(result)});
  closeActionsPane();
  return true;
}

bool LauncherPanel::runResult(std::string_view providerId, const std::string& id) {
  LauncherProvider* provider = providerOf({.providerId = std::string(providerId)});
  auto result = provider == nullptr ? std::nullopt : provider->resultById(id);
  if (!result.has_value()) {
    return false;
  }
  result->providerId = std::string(providerId);
  if (result->control.has_value() && result->control->kind == LauncherControl::Kind::Switch) {
    return provider->setControl(*result, result->control->on ? 0.0 : 1.0);
  }
  if (!provider->activate(*result)) {
    return false;
  }
  if (provider->trackUsage() && (m_config == nullptr || m_config->config().shell.launcher.trackUsage)) {
    m_usageTracker.record(providerId, id);
  }
  if (provider->pastes(id) && m_onCopiedActivation) {
    m_onCopiedActivation(false); // a key for a text pastes it, as Enter in the launcher does
  }
  return true;
}

SnippetProvider* LauncherPanel::snippetProvider() const {
  return dynamic_cast<SnippetProvider*>(providerOf({.providerId = std::string(SnippetProvider::kId)}));
}

bool LauncherPanel::toggleFavorite(const LauncherResult& result) {
  if (m_config == nullptr) {
    return false;
  }
  std::vector<std::string> favorites = m_config->config().shell.launcher.favorites;
  if (std::erase(favorites, target(result)) == 0) {
    favorites.push_back(target(result));
  }
  if (!m_config->setOverride({"shell", "launcher", "favorites"}, std::move(favorites))) {
    return false;
  }
  reapplyCurrentQuery();
  return true;
}
