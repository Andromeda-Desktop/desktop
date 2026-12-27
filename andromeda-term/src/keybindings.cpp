#include "keybindings.h"

#include "i18n/i18n.h"

#include "protocols/key_names.h"

#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <ranges>
#include <string_view>
#include <utility>

namespace term {

  namespace {

    // KeyMod bits (andromeda-ui core/input/key_modifiers.h); terminal_window.cpp asserts they match.
    constexpr std::uint32_t kShift = 1U << 0;
    constexpr std::uint32_t kCtrl = 1U << 1;
    constexpr std::uint32_t kAlt = 1U << 2;
    constexpr std::uint32_t kSuper = 1U << 3;

    constexpr std::array<ActionInfo, kActionCount> kActions{{
        {Action::NewSession, "new_session", "ctrl+shift+t"},
        {Action::NewAgent, "new_agent", "ctrl+shift+a"},
        {Action::NewWindow, "new_window", "ctrl+shift+n"},
        {Action::CloseSession, "close_session", "ctrl+shift+w"},
        {Action::Preferences, "preferences", "ctrl+comma"},
        {Action::Find, "find", "ctrl+shift+f"},
        {Action::SearchSessions, "search_sessions", "ctrl+shift+k"},
        {Action::SecureEntry, "secure_keyboard_entry", "ctrl+shift+s"},
        {Action::ShowScrollback, "show_scrollback", "ctrl+shift+h"},
        {Action::FontBigger, "font_bigger", "ctrl+equal ctrl+shift+equal"},
        {Action::FontSmaller, "font_smaller", "ctrl+minus ctrl+shift+minus"},
        {Action::FontReset, "font_reset", "ctrl+0 ctrl+shift+0"},
        {Action::NextRecent, "next_recent", "ctrl+tab"},
        {Action::PreviousRecent, "previous_recent", "ctrl+shift+tab"},
        {Action::PreviousSession, "previous_session", "ctrl+page_up"},
        {Action::NextSession, "next_session", "ctrl+page_down"},
        {Action::Session1, "session_1", "ctrl+1"},
        {Action::Session2, "session_2", "ctrl+2"},
        {Action::Session3, "session_3", "ctrl+3"},
        {Action::Session4, "session_4", "ctrl+4"},
        {Action::Session5, "session_5", "ctrl+5"},
        {Action::Session6, "session_6", "ctrl+6"},
        {Action::Session7, "session_7", "ctrl+7"},
        {Action::Session8, "session_8", "ctrl+8"},
        {Action::Session9, "session_9", "ctrl+9"},
        {Action::FocusLeft, "focus_pane_left", "ctrl+alt+left"},
        {Action::FocusRight, "focus_pane_right", "ctrl+alt+right"},
        {Action::FocusUp, "focus_pane_up", "ctrl+alt+up"},
        {Action::FocusDown, "focus_pane_down", "ctrl+alt+down"},
        {Action::MovePaneLeft, "move_pane_left", "ctrl+alt+shift+left"},
        {Action::MovePaneRight, "move_pane_right", "ctrl+alt+shift+right"},
        {Action::MovePaneUp, "move_pane_up", "ctrl+alt+shift+up"},
        {Action::MovePaneDown, "move_pane_down", "ctrl+alt+shift+down"},
        {Action::SplitRight, "split_right", "ctrl+shift+d"},
        {Action::SplitDown, "split_down", "ctrl+shift+e"},
        {Action::SplitLeft, "split_left", ""},
        {Action::SplitUp, "split_up", ""},
        {Action::RotateSplit, "rotate_split", "ctrl+alt+r"},
        {Action::MoveSessionUp, "move_session_up", "ctrl+shift+page_up"},
        {Action::MoveSessionDown, "move_session_down", "ctrl+shift+page_down"},
        {Action::ReopenClosed, "reopen_closed", "ctrl+shift+z"},
        {Action::Copy, "copy", "ctrl+shift+c"},
        {Action::Paste, "paste", "ctrl+shift+v"},
        {Action::CopyLastOutput, "copy_last_output", "ctrl+shift+x"},
        {Action::PreviousPrompt, "previous_prompt", "ctrl+shift+up"},
        {Action::NextPrompt, "next_prompt", "ctrl+shift+down"},
        {Action::ScrollPageUp, "scroll_page_up", "shift+page_up"},
        {Action::ScrollPageDown, "scroll_page_down", "shift+page_down"},
        {Action::CommandPalette, "command_palette", "ctrl+shift+p"},
        {Action::ToggleSidebar, "toggle_sidebar", "ctrl+shift+b"},
        {Action::PreviousWorkspace, "previous_workspace", "ctrl+alt+page_up"},
        {Action::NextWorkspace, "next_workspace", "ctrl+alt+page_down"},
        {Action::SelectAll, "select_all", ""},
        {Action::ClearScrollback, "clear_scrollback", "ctrl+shift+l"},
        {Action::ResetTerminal, "reset_terminal", ""},
        {Action::ResizeSplitLeft, "resize_split_left", "alt+shift+left"},
        {Action::ResizeSplitRight, "resize_split_right", "alt+shift+right"},
        {Action::ResizeSplitUp, "resize_split_up", "alt+shift+up"},
        {Action::ResizeSplitDown, "resize_split_down", "alt+shift+down"},
        {Action::BrowseFiles, "browse_files", "ctrl+shift+o"},
        {Action::OpenLinks, "open_links", "ctrl+shift+j"},
        {Action::FullPane, "full_pane", "ctrl+shift+m"},
    }};
    static_assert(
        [] {
          for (std::size_t i = 0; i < kActions.size(); ++i) {
            if (static_cast<std::size_t>(kActions[i].action) != i) {
              return false;
            }
          }
          return true;
        }(),
        "kActions is in Action order");

    std::string lower(std::string_view text) {
      std::string out(text);
      std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return out;
    }

    std::uint32_t normalSym(std::uint32_t sym) {
      return sym == XKB_KEY_ISO_Left_Tab ? XKB_KEY_Tab : xkb_keysym_to_lower(sym);
    }

  } // namespace

  std::span<const ActionInfo> actionTable() { return kActions; }

  std::string actionLabel(const ActionInfo& info) { return i18n::tr("terminal.action." + i18n::keySegment(info.name)); }

  std::optional<Action> actionNamed(std::string_view name) {
    const auto it = std::ranges::find(kActions, name, &ActionInfo::name);
    return it != kActions.end() ? std::optional(it->action) : std::nullopt;
  }

  std::optional<Chord> parseChord(std::string_view spec) {
    Chord chord;
    for (;;) {
      const std::size_t plus = spec.find('+', 1); // "ctrl++" names the plus key
      const std::string part = lower(spec.substr(0, plus));
      if (plus == std::string_view::npos) {
        xkb_keysym_t sym = XKB_KEY_NoSymbol;
        if (part.size() == 1) {
          sym = xkb_utf32_to_keysym(static_cast<std::uint32_t>(static_cast<unsigned char>(part[0])));
        } else if (!part.empty()) {
          sym = xkb_keysym_from_name(std::string(key_names::keysymName(part)).c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
        }
        if (sym == XKB_KEY_NoSymbol) {
          return std::nullopt;
        }
        chord.sym = normalSym(sym);
        return chord;
      }
      const auto mod = key_names::modifier(part);
      if (!mod || *mod == key_names::Modifier::Super) {
        return std::nullopt; // Super belongs to the desktop
      }
      chord.modifiers |= *mod == key_names::Modifier::Ctrl ? kCtrl : *mod == key_names::Modifier::Shift ? kShift : kAlt;
      spec.remove_prefix(plus + 1);
    }
  }

  std::string chordLabel(Chord chord, std::string_view separator) {
    std::string out;
    for (const auto& [bit, name] : {std::pair{kCtrl, "Ctrl"}, std::pair{kAlt, "Alt"}, std::pair{kShift, "Shift"}}) {
      if ((chord.modifiers & bit) != 0) {
        out.append(name).append(separator);
      }
    }
    switch (chord.sym) {
      case XKB_KEY_Page_Up: return out + "PgUp";
      case XKB_KEY_Page_Down: return out + "PgDn";
      default: break;
    }
    if (const std::uint32_t cp = xkb_keysym_to_utf32(chord.sym); cp > 0x20 && cp < 0x7f) {
      return out + static_cast<char>(std::toupper(static_cast<int>(cp)));
    }
    std::array<char, 64> name{};
    if (xkb_keysym_get_name(chord.sym, name.data(), name.size()) > 0) {
      out += name.data();
    }
    return out;
  }

  Keybindings::Keybindings() {
    for (const ActionInfo& info : kActions) {
      for (const auto part : std::views::split(info.chord, ' ')) {
        if (const auto chord = parseChord(std::string_view(part))) {
          m_chords[static_cast<std::size_t>(info.action)].push_back(*chord);
        }
      }
    }
  }

  void Keybindings::bind(Action action, std::vector<Chord> chords) {
    for (std::vector<Chord>& other : m_chords) {
      std::erase_if(other, [&chords](const Chord& c) { return std::ranges::contains(chords, c); });
    }
    m_chords[static_cast<std::size_t>(action)] = std::move(chords);
  }

  Chord chordOf(std::uint32_t sym, std::uint32_t unshifted, std::uint32_t modifiers) {
    // A printable key matches by its unshifted character, so Ctrl+Shift+= is "ctrl+shift+equal", not "plus".
    return {.sym = unshifted >= 0x20 && unshifted != 0x7f ? normalSym(xkb_utf32_to_keysym(unshifted)) : normalSym(sym),
            .modifiers = modifiers & (kCtrl | kShift | kAlt | kSuper)};
  }

  std::string chordSpec(Chord chord) {
    std::string out;
    for (const auto& [bit, name] : {std::pair{kCtrl, "ctrl+"}, std::pair{kAlt, "alt+"}, std::pair{kShift, "shift+"}}) {
      if ((chord.modifiers & bit) != 0) {
        out += name;
      }
    }
    if (const std::uint32_t cp = xkb_keysym_to_utf32(chord.sym); cp > 0x20 && cp < 0x7f) {
      return out + static_cast<char>(cp);
    }
    std::array<char, 64> name{};
    if (xkb_keysym_get_name(chord.sym, name.data(), name.size()) > 0) {
      out += lower(name.data());
    }
    return out;
  }

  std::optional<Action> Keybindings::actionOf(Chord chord) const {
    for (std::size_t i = 0; i < m_chords.size(); ++i) {
      if (std::ranges::contains(m_chords[i], chord)) {
        return static_cast<Action>(i);
      }
    }
    return std::nullopt;
  }

  std::optional<Action> Keybindings::match(std::uint32_t sym, std::uint32_t unshifted, std::uint32_t modifiers) const {
    return actionOf(chordOf(sym, unshifted, modifiers));
  }

  std::string Keybindings::label(Action action, std::string_view separator) const {
    const std::vector<Chord>& list = chords(action);
    return list.empty() ? std::string{} : chordLabel(list.front(), separator);
  }

} // namespace term
