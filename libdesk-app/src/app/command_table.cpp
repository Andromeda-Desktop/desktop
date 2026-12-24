#include "app/command_table.h"

#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "i18n/i18n.h"

#include <algorithm>
#include <xkbcommon/xkbcommon.h>

namespace {
  constexpr Logger kLog("app-commands");

  // Shift turns "z" into "Z"; a chord written as Ctrl+Shift+Z must match either keysym.
  std::uint32_t normalized(std::uint32_t sym) {
    return xkb_keysym_to_lower(sym == XKB_KEY_ISO_Left_Tab ? static_cast<std::uint32_t>(XKB_KEY_Tab) : sym);
  }

  bool chordMatches(const KeyChord& chord, std::uint32_t sym, std::uint32_t modifiers) {
    return chord.modifiers == modifiers && normalized(chord.sym) == normalized(sym);
  }

  bool holds(const AppCommand& command, std::uint32_t sym, std::uint32_t modifiers) {
    return (command.shortcut.has_value() && chordMatches(*command.shortcut, sym, modifiers))
        || (command.alternate.has_value() && chordMatches(*command.alternate, sym, modifiers));
  }

  // Shift is part of typing a printable symbol such as "plus", but not of a letter or of Tab.
  bool shiftTypesSymbol(std::uint32_t sym, std::uint32_t modifiers) {
    return (modifiers & KeyMod::Shift) != 0 && xkb_keysym_to_utf32(sym) > 0x20
        && xkb_keysym_to_lower(sym) == xkb_keysym_to_upper(sym);
  }
} // namespace

void CommandTable::add(AppCommand command) {
  remove(command.id);
  m_defaults.insert_or_assign(command.id, Chords{command.shortcut, command.alternate});
  if (const auto chosen = m_overrides.find(command.id); chosen != m_overrides.end()) {
    command.shortcut = chosen->second;
    command.alternate.reset();
  }
  for (std::optional<KeyChord>* slot : {&command.shortcut, &command.alternate}) {
    if (!slot->has_value()) {
      continue;
    }
    const KeyChord chord = **slot;
    // An owner with an enabled predicate shares the chord: match() runs the first enabled one.
    const auto owner = std::ranges::find_if(m_commands, [&](const AppCommand& c) {
      return !c.enabled && holds(c, chord.sym, chord.modifiers);
    });
    if (owner != m_commands.end()) {
      kLog.warn("shortcut {} of {} is held by {}; dropped", keyChordToString(chord), command.id, owner->id);
      slot->reset();
    }
  }
  m_commands.push_back(std::move(command));
}

void CommandTable::remove(std::string_view id) {
  std::erase_if(m_commands, [&](const AppCommand& c) { return c.id == id; });
}

const AppCommand* CommandTable::holder(const KeyChord& chord) const {
  const auto it = std::ranges::find_if(m_commands, [&](const AppCommand& c) { return holds(c, chord.sym, chord.modifiers); });
  return it == m_commands.end() ? nullptr : &*it;
}

bool CommandTable::setShortcut(std::string_view id, std::optional<KeyChord> chord) {
  if (chord.has_value()) {
    const AppCommand* other = holder(*chord);
    if (other != nullptr && other->id != id) {
      return false;
    }
  }
  m_overrides.insert_or_assign(std::string(id), chord);
  const auto it = std::ranges::find_if(m_commands, [&](const AppCommand& c) { return c.id == id; });
  if (it != m_commands.end()) {
    it->shortcut = chord;
    it->alternate.reset();
  }
  return true;
}

void CommandTable::resetShortcut(std::string_view id) {
  if (const auto chosen = m_overrides.find(id); chosen != m_overrides.end()) {
    m_overrides.erase(chosen);
  }
  const auto it = std::ranges::find_if(m_commands, [&](const AppCommand& c) { return c.id == id; });
  const auto original = m_defaults.find(id);
  if (it == m_commands.end() || original == m_defaults.end()) {
    return;
  }
  it->shortcut.reset();
  it->alternate.reset();
  const auto restore = [&](const std::optional<KeyChord>& chord, std::optional<KeyChord>& slot) {
    if (!chord.has_value()) {
      return;
    }
    const AppCommand* other = holder(*chord);
    // As in add(): two commands with an enabled predicate can share the chord they were both given.
    const bool shared = other != nullptr && other->enabled && it->enabled && !m_overrides.contains(other->id);
    if (other == nullptr || other == &*it || shared) {
      slot = chord;
    } else {
      kLog.warn("default shortcut {} of {} is held by {}; left unbound", keyChordToString(*chord), it->id, other->id);
    }
  };
  restore(original->second.first, it->shortcut);
  restore(original->second.second, it->alternate);
}

const AppCommand* CommandTable::find(std::string_view id) const {
  const auto it = std::ranges::find_if(m_commands, [&](const AppCommand& c) { return c.id == id; });
  return it == m_commands.end() ? nullptr : &*it;
}

bool CommandTable::isEnabled(std::string_view id) const {
  const AppCommand* command = find(id);
  return command != nullptr && (!command->enabled || command->enabled());
}

bool CommandTable::run(std::string_view id) const {
  const AppCommand* command = find(id);
  if (command == nullptr || !command->run || (command->enabled && !command->enabled())) {
    return false;
  }
  // Copy: the command may replace the table entry while it runs.
  const auto run = command->run;
  run();
  return true;
}

const AppCommand* CommandTable::match(std::uint32_t sym, std::uint32_t modifiers) const {
  const auto find = [&](std::uint32_t mods) -> const AppCommand* {
    for (const AppCommand& command : m_commands) {
      if (holds(command, sym, mods) && (!command.enabled || command.enabled())) {
        return &command;
      }
    }
    return nullptr;
  };
  if (const AppCommand* exact = find(modifiers)) {
    return exact;
  }
  return shiftTypesSymbol(sym, modifiers) ? find(modifiers & ~KeyMod::Shift) : nullptr;
}

bool CommandTable::handleKey(std::uint32_t sym, std::uint32_t modifiers) const {
  const AppCommand* command = match(sym, modifiers);
  if (command == nullptr || !command->run) {
    return false;
  }
  // Copy: the command may replace the table entry while it runs.
  const auto run = command->run;
  run();
  return true;
}

void CommandTable::setGroupTitle(std::string group, std::string title) {
  if (auto it = std::ranges::find(m_groupTitles, group, &std::pair<std::string, std::string>::first); it != m_groupTitles.end()) {
    it->second = std::move(title);
  } else {
    m_groupTitles.emplace_back(std::move(group), std::move(title));
  }
}

std::string CommandTable::groupTitle(const std::string& group) const {
  if (auto it = std::ranges::find(m_groupTitles, group, &std::pair<std::string, std::string>::first); it != m_groupTitles.end()) {
    return it->second;
  }
  static constexpr std::pair<std::string_view, std::string_view> kShared[] = {
      {"File", "desk.menu.file"}, {"Edit", "desk.menu.edit"}, {"View", "desk.menu.view"},
      {"Go", "desk.menu.go"},     {"Window", "desk.menu.window"},
  };
  for (const auto& [id, key] : kShared) {
    if (group == id) {
      return i18n::tr(key);
    }
  }
  return group;
}
