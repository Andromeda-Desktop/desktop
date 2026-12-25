#include "launcher/command_provider.h"

#include "i18n/i18n.h"
#include "shell/settings/shortcut_actions.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <ranges>

namespace {

  constexpr std::size_t kMaxResults = 8;
  constexpr std::string_view kLevel = "level:";
  constexpr std::string_view kSet = "set:";
  // A command that changes or captures what is under the launcher waits until the launcher has left the screen, as the
  // launcher's auto-paste does.
  constexpr std::chrono::milliseconds kAfterClose{150};
  constexpr double kMaxWorkspace = 64.0;

  struct LevelCommand {
    std::string_view id;
    std::string_view command; // "andromeda-shell msg <command> 40%"
    std::string_view glyph;
    std::string_view words; // what finds it besides its title, folded
  };
  constexpr auto kLevels = std::to_array<LevelCommand>({
      {"volume", "volume-set", "volume", "volume sound speaker"},
      {"microphone", "mic-volume-set", "microphone", "microphone mic input"},
      {"brightness", "brightness-set", "brightness-up", "brightness screen display"},
  });

  // Snapping needs a side, which Settings > Shortcuts asks for in a field of its own.
  constexpr auto kSides = std::to_array<std::string_view>({"left", "right", "top", "bottom"});

  std::string tr(std::string_view key) { return i18n::tr(std::string("launcher.commands.") + std::string(key)); }

  std::string levelText(double value) { return std::format("{}%", std::lround(value)); }

  bool stays(std::string_view action) {
    return settings::shellCategory(settings::shellCommand(action).value_or(""), {}) == "media";
  }

  std::string glyphFor(std::string_view command) {
    constexpr auto kGlyphs = std::to_array<std::pair<std::string_view, std::string_view>>({
        {"screenshot", "screenshot"}, {"screen-record", "video"}, {"volume-mute", "volume-x"}, {"volume", "volume"},
        {"mic-mute", "microphone-mute"}, {"media", "player-play"}, {"brightness", "brightness-up"},
        {"session lock", "lock"}, {"window", "app-window"}, {"column", "app-window"}, {"workspace", "layout-board"},
        {"panel", "rectangle"}, {"read-aloud", "volume"}, {"captions", "badge-cc"}, {"dictate", "microphone"},
        {"copy-text", "text-recognition"},
    });
    const auto it = std::ranges::find_if(kGlyphs, [command](const auto& g) { return command.starts_with(g.first); });
    return std::string(it == kGlyphs.end() ? "command" : it->second);
  }

} // namespace

bool launcher::matchesWords(std::string_view query, std::string_view text) {
  return std::ranges::all_of(std::views::split(query, ' '), [text](const auto& part) {
    const std::string_view word(part);
    return word.empty() || std::ranges::any_of(std::views::split(text, ' '), [word](const auto& candidate) {
      return std::string_view(candidate).starts_with(word);
    });
  });
}

launcher::TypedValue launcher::typedValue(std::string_view text) {
  std::string words = StringUtils::foldForSearch(StringUtils::trim(text));
  std::string_view number = words;
  if (number.ends_with('%')) {
    number.remove_suffix(1);
    number = StringUtils::trimRightView(number);
  }
  const auto space = number.rfind(' ');
  if (space == std::string_view::npos) {
    return {.words = std::move(words), .value = std::nullopt};
  }
  number.remove_prefix(space + 1);
  int value = 0;
  const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), value);
  if (number.empty() || error != std::errc{} || end != number.data() + number.size() || value < 0) {
    return {.words = std::move(words), .value = std::nullopt};
  }
  words.resize(words.find_last_not_of(' ', space) + 1);
  return {.words = std::move(words), .value = value};
}

std::string launcher::chordText(std::string_view chord) {
  std::string key(chord);
  std::ranges::replace(key, '+', ' ');
  if (key.starts_with("Mod ")) {
    key.replace(0, 3, "Super");
  }
  return key;
}

std::vector<launcher::Command> launcher::commands(
    const std::vector<CompositorAction>& actions, const std::vector<CompositorKeybind>& keybinds
) {
  std::vector<Command> out;
  const auto add = [&](std::string action, std::string title, std::string glyph, bool named) {
    // A shortcut may spawn the shell command instead of naming it.
    const auto command = settings::shellCommand(action);
    const auto bind = std::ranges::find_if(keybinds, [&](const CompositorKeybind& b) {
      return command.has_value() ? settings::shellCommand(b.action) == command : b.action == action;
    });
    std::string key = bind != keybinds.end() ? chordText(bind->chord) : std::string{};
    out.push_back({.action = std::move(action), .title = std::move(title), .glyph = std::move(glyph),
                   .key = std::move(key), .named = named});
  };
  for (const std::string_view command : settings::shellActions()) {
    // The launcher is open already; Settings, Activity and the microphone's switch are results of their own.
    if (!command.starts_with("panel-toggle launcher") && command != "settings-open" && command != "activity-open"
        && command != "mic-mute") {
      add("shell:" + std::string(command), settings::shellTitle(command), glyphFor(command), true);
    }
  }
  if (std::ranges::contains(actions, "window-snap", &CompositorAction::name)) {
    for (const std::string_view side : kSides) {
      add(std::format("window-snap:{}", side), tr(std::format("snap-{}", side)), "app-window", true);
    }
  }
  for (const CompositorAction& action : actions) {
    if (action.param.empty() && !action.summary.empty()) {
      add(action.name, action.summary, glyphFor(action.name), false);
    }
  }
  return out;
}

std::vector<LauncherResult>
launcher::commandResults(const std::vector<Command>& commands, std::string_view text) {
  const std::string query = StringUtils::foldForSearch(StringUtils::trim(text));
  std::vector<LauncherResult> results;
  for (const Command& command : commands) {
    const std::string title = StringUtils::foldForSearch(command.title);
    if (!launcher::matchesWords(query, title)) {
      continue;
    }
    // "screenshot" takes one before it opens the settings page of that name. A compositor summary goes under every other
    // real match.
    const double score = query.empty() ? 0.0
        : !command.named               ? 3.0
        : title == query               ? 1650.0
        : title.starts_with(query)     ? 1580.0
                                       : 1100.0;
    results.push_back({
        .id = command.action,
        .title = command.title,
        .subtitle = command.key.empty() ? i18n::tr("launcher.commands.kind") : command.key,
        .glyphName = command.glyph,
        .score = score,
    });
  }
  std::ranges::stable_sort(results, std::ranges::greater{}, &LauncherResult::score);
  if (!query.empty() && results.size() > kMaxResults) {
    results.resize(kMaxResults);
  }
  return results;
}

std::string CommandProvider::displayName() const { return tr("title"); }

std::vector<LauncherResult> CommandProvider::levels(std::string_view text) const {
  const auto typed = launcher::typedValue(text);
  std::vector<LauncherResult> out;
  if (typed.words.size() < 3) {
    return out;
  }
  for (const LevelCommand& command : kLevels) {
    const std::string name = tr(command.id);
    if (!launcher::matchesWords(typed.words, StringUtils::foldForSearch(name) + ' ' + std::string(command.words))) {
      continue;
    }
    const auto level = m_hooks.level ? m_hooks.level(command.id) : std::nullopt;
    if (!level.has_value()) {
      continue;
    }
    LauncherResult result{
        .id = std::string(kLevel) + std::string(command.id), .title = name,
        .subtitle = i18n::tr("launcher.commands.kind"), .glyphName = std::string(command.glyph),
        // A typed value says what the user wants; the name alone is one match among others.
        .score = typed.value.has_value() ? 2500.0 : StringUtils::foldForSearch(name) == typed.words ? 1900.0 : 1200.0,
    };
    const double now = std::ranges::contains(m_set, result.id, [](const auto& set) { return set.first; })
        ? m_set.at(result.id) : level->value;
    const double value = std::min(typed.value.value_or(now), level->max);
    if (typed.value.has_value()) {
      result.id = std::string(kSet) + std::string(command.id);
      result.title = i18n::tr("launcher.commands.set-level", "name", name, "value", levelText(value));
    }
    result.control = LauncherControl{
        .kind = LauncherControl::Kind::Level, .value = value, .maxValue = level->max, .step = 5.0,
        .text = levelText(value), .typed = typed.value.has_value()
    };
    out.push_back(std::move(result));
  }
  return out;
}

std::vector<LauncherResult> CommandProvider::query(std::string_view text) const {
  auto out = levels(text);
  const SettingsControl* compositor = m_hooks.compositor ? m_hooks.compositor() : nullptr;
  static const std::vector<CompositorAction> kNoActions;
  static const std::vector<CompositorKeybind> kNoKeybinds;
  const auto typed = launcher::typedValue(text);
  if (typed.value.has_value() && *typed.value >= 1.0 && *typed.value <= kMaxWorkspace && typed.words.size() >= 2
      && compositor != nullptr
      && launcher::matchesWords(typed.words, StringUtils::foldForSearch(tr("workspace-words")) + " workspace desktop")) {
    const int position = static_cast<int>(*typed.value);
    out.push_back({
        .id = std::format("workspace-switch:{}", position),
        .title = i18n::tr("launcher.commands.workspace", "index", position),
        .subtitle = i18n::tr("launcher.commands.kind"),
        .glyphName = "layout-board",
        .score = 2500.0,
    });
  }
  auto named = launcher::commandResults(
      launcher::commands(
          compositor != nullptr ? compositor->actions() : kNoActions,
          compositor != nullptr ? compositor->keybinds() : kNoKeybinds
      ),
      text
  );
  std::ranges::move(named, std::back_inserter(out));
  return out;
}

std::optional<LauncherResult> CommandProvider::resultById(const std::string& id) const {
  if (id.starts_with(kSet)) {
    return resultById(std::string(kLevel) + id.substr(kSet.size())); // the value was for that one time
  }
  if (id.starts_with(kLevel)) {
    return resultWithId(levels(tr(std::string_view(id).substr(kLevel.size()))), id);
  }
  return resultWithId(query({}), id);
}

bool CommandProvider::activate(const LauncherResult& result) {
  if (!m_hooks.run || (!result.providerId.empty() && result.providerId != id())) {
    return false;
  }
  const auto run = [this, action = result.id, title = result.title] {
    if (!m_hooks.run(action) && m_hooks.failed) {
      m_hooks.failed(title);
    }
  };
  if (stays(result.id)) {
    run(); // "volume up" again and again is one trip
    return false;
  }
  m_run.start(kAfterClose, run);
  return true;
}

std::optional<LauncherControl> CommandProvider::control(const LauncherResult& result) const {
  auto control = result.control;
  if (const auto it = m_set.find(result.id); control.has_value() && it != m_set.end()) {
    control->value = it->second;
    control->text = levelText(it->second);
  }
  return control;
}

bool CommandProvider::setControl(const LauncherResult& result, double value) {
  const std::string_view id = result.id;
  const auto command = std::ranges::find_if(kLevels, [id](const LevelCommand& level) {
    return id.starts_with(kLevel) ? id.substr(kLevel.size()) == level.id
                                  : id.starts_with(kSet) && id.substr(kSet.size()) == level.id;
  });
  if (command == kLevels.end() || !m_hooks.run || !result.control.has_value()) {
    return false;
  }
  if (!result.control->typed && !m_before.has_value()) {
    m_before = result.control->value;
  }
  const double clamped = std::clamp(value, 0.0, result.control->maxValue);
  if (!m_hooks.run(std::format("shell:{} {}", command->command, levelText(clamped)))) {
    if (m_hooks.failed) {
      m_hooks.failed(result.title);
    }
    return false;
  }
  m_set[std::string(kLevel) + std::string(command->id)] = clamped;
  return true;
}

void CommandProvider::endControl(const LauncherResult& result, bool keep) {
  const auto before = std::exchange(m_before, std::nullopt);
  if (!keep && before.has_value()) {
    (void)setControl(result, *before);
    m_before.reset();
  }
}

void CommandProvider::reset() {
  m_set.clear();
  m_before.reset();
}
