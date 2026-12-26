#pragma once

#include "launcher/launcher_provider.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The rules every launcher look shares: which key runs which action, how typed text filters them, and how an action
// that cannot be undone asks for a second pick. No drawing here.
namespace launcher_actions {

  // The first action is the result's Enter action; the panel runs it as an activation.
  inline constexpr std::string_view kOpen = "open";

  // The key text an action shows: "↩" for the first, "Ctrl ↩" for the second, else its own key, else empty.
  [[nodiscard]] std::string keyText(const std::vector<LauncherAction>& actions, std::size_t index);

  // The action key a press stands for. Copy and Delete also edit the search text, which keeps them while text is
  // selected and, for Delete, while the caret has text after it.
  struct TextState {
    bool selection = false;
    bool caretAtEnd = true;
  };
  [[nodiscard]] LauncherActionKey keyFor(std::uint32_t sym, std::uint32_t modifiers, TextState text);

  // The row that a press picks in a menu of the actions: the keys that keyText shows, but for Enter alone, which
  // picks the selected row.
  [[nodiscard]] std::optional<std::size_t>
  rowForKey(const std::vector<LauncherAction>& actions, std::uint32_t sym, std::uint32_t modifiers);

  [[nodiscard]] const LauncherAction* find(const std::vector<LauncherAction>& actions, std::string_view id);
  [[nodiscard]] const LauncherAction* findKey(const std::vector<LauncherAction>& actions, LauncherActionKey key);

  // The actions whose title has a word starting with each typed word, in list order. With text, submenu rows join the
  // list, titled "Open With: Viewer", so typing an app's name reaches it.
  [[nodiscard]] std::vector<LauncherAction> filter(const std::vector<LauncherAction>& actions, std::string_view text);

  // The row to start on: the choice in use in a plain list, and with text the first one that changes something, so
  // "workspace" and Enter never move a window to where it is.
  [[nodiscard]] std::size_t firstPick(const std::vector<LauncherAction>& shown, bool typed);

  // Two picks for one action. A held key repeats and a double click lands twice, so the second pick counts only after
  // the key went up and a moment passed.
  class Confirm {
  public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto kMinimumGap = std::chrono::milliseconds(400);

    // True when this pick confirms the one before it; false arms `id` and the caller asks for another.
    [[nodiscard]] bool pick(std::string_view id, Clock::time_point now = Clock::now());
    void keyReleased() noexcept { m_released = true; }
    void clear() noexcept { m_id.clear(); }
    [[nodiscard]] bool armed() const noexcept { return !m_id.empty(); }
    [[nodiscard]] const std::string& id() const noexcept { return m_id; }

  private:
    std::string m_id;
    Clock::time_point m_at;
    bool m_released = false;
  };

} // namespace launcher_actions
