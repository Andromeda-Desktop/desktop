#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>

namespace andromeda {

  // The one copy that rule CB1 (client_trust.h) refused and that waits for the user's answer. Every held copy ends once:
  // set by an Allow for its own serial, cancelled, or gone with its client.
  class ClipboardAsk {
  public:
    struct Copy {
      std::function<void()> set;
      std::function<void()> cancel;
    };
    struct Shell {
      // False when no shell can show the question.
      std::function<bool(uint32_t serial, const std::string& app)> ask;
      std::function<void(uint32_t serial)> end;
    };

    explicit ClipboardAsk(Shell shell) : m_shell(std::move(shell)) {}

    // A refused copy of `app` (its app group, empty when unknown). False: not held, the caller cancels it. A newer copy
    // of the same app replaces the held one.
    [[nodiscard]] bool refused(const std::string& app, Copy copy);
    // The user's answer; one for another serial is late and does nothing.
    void answer(uint32_t serial, bool allow);
    // No answer came in time. As after a dismissal, the app is not asked about again until it had the focus.
    void expire();
    // The session locked or lost its shell: that is no answer, so the app may ask again.
    void drop();
    // The client took its copy back or quit.
    void gone();
    void focused(std::string_view app);

    [[nodiscard]] bool holding() const { return m_held.has_value(); }

  private:
    struct Held {
      uint32_t serial = 0;
      std::string app;
      Copy copy;
    };
    [[nodiscard]] Held take();

    Shell m_shell;
    std::optional<Held> m_held;
    std::unordered_set<std::string> m_quiet;
    uint32_t m_serial = 0;
  };

} // namespace andromeda
