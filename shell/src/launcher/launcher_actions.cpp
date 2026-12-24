#include "launcher/launcher_actions.h"

#include "core/input/key_modifiers.h"
#include "util/string_utils.h"

#include <algorithm>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace launcher_actions {

  namespace {

    std::vector<std::string> words(std::string_view text) {
      std::vector<std::string> out;
      std::string word;
      for (const char c : StringUtils::toLower(std::string(text)) + " ") {
        if (c == ' ' || c == ':' || c == '-') {
          if (!word.empty()) {
            out.push_back(std::move(word));
            word.clear();
          }
        } else {
          word.push_back(c);
        }
      }
      return out;
    }

    bool matches(std::string_view title, const std::vector<std::string>& typed) {
      const auto own = words(title);
      return std::ranges::all_of(typed, [&](const std::string& t) {
        return std::ranges::any_of(own, [&](const std::string& w) { return w.starts_with(t); });
      });
    }

  } // namespace

  std::string keyText(const std::vector<LauncherAction>& actions, std::size_t index) {
    if (index >= actions.size() || !actions[index].children.empty()) {
      return {};
    }
    if (index == 0) {
      return "↩";
    }
    if (index == 1) {
      return "Ctrl ↩";
    }
    switch (actions[index].key) {
    case LauncherActionKey::None:
      return {};
    case LauncherActionKey::Copy:
      return "Ctrl C";
    case LauncherActionKey::QuickLook:
      return "Ctrl Y";
    case LauncherActionKey::Pin:
      return "Ctrl .";
    case LauncherActionKey::Delete:
      return "Ctrl Del";
    }
    return {};
  }

  LauncherActionKey keyFor(std::uint32_t sym, std::uint32_t modifiers, TextState text) {
    if (sym == XKB_KEY_y || sym == XKB_KEY_Y) {
      return (modifiers & ~KeyMod::Shift) == KeyMod::Ctrl ? LauncherActionKey::QuickLook : LauncherActionKey::None;
    }
    if (modifiers != KeyMod::Ctrl) {
      return LauncherActionKey::None;
    }
    switch (sym) {
    case XKB_KEY_c:
    case XKB_KEY_C:
      return text.selection ? LauncherActionKey::None : LauncherActionKey::Copy;
    case XKB_KEY_period:
      return LauncherActionKey::Pin;
    case XKB_KEY_Delete:
    case XKB_KEY_KP_Delete:
      return text.selection || !text.caretAtEnd ? LauncherActionKey::None : LauncherActionKey::Delete;
    default:
      return LauncherActionKey::None;
    }
  }

  const LauncherAction* find(const std::vector<LauncherAction>& actions, std::string_view id) {
    for (const LauncherAction& action : actions) {
      if (action.id == id) {
        return &action;
      }
      if (const auto* child = find(action.children, id); child != nullptr) {
        return child;
      }
    }
    return nullptr;
  }

  const LauncherAction* findKey(const std::vector<LauncherAction>& actions, LauncherActionKey key) {
    if (key == LauncherActionKey::None) {
      return nullptr;
    }
    const auto it = std::ranges::find(actions, key, &LauncherAction::key);
    return it == actions.end() ? nullptr : &*it;
  }

  std::vector<LauncherAction> filter(const std::vector<LauncherAction>& actions, std::string_view text) {
    const auto typed = words(text);
    if (typed.empty()) {
      return actions;
    }
    std::vector<LauncherAction> out;
    for (const LauncherAction& action : actions) {
      if (action.children.empty()) {
        if (matches(action.title, typed)) {
          out.push_back(action);
        }
        continue;
      }
      for (LauncherAction child : action.children) {
        child.title = action.title + ": " + child.title;
        if (matches(child.title, typed)) {
          out.push_back(std::move(child));
        }
      }
    }
    return out;
  }

  std::size_t firstPick(const std::vector<LauncherAction>& shown, bool typed) {
    const auto it = std::ranges::find(shown, !typed, &LauncherAction::checked);
    return it == shown.end() ? 0 : static_cast<std::size_t>(it - shown.begin());
  }

  bool Confirm::pick(std::string_view id, Clock::time_point now) {
    if (m_id == id) {
      if (m_released && now - m_at >= kMinimumGap) {
        clear();
        return true;
      }
      // Too soon, or the key is still held: the wait starts again, so key repeat never adds up to a yes.
      m_at = now;
      return false;
    }
    m_id = id;
    m_at = now;
    m_released = false;
    return false;
  }

} // namespace launcher_actions
