#pragma once

#include "core/signal.h"

#include <cstdint>
#include <functional>
#include <utility>

// What happens on the desktop, as the eye in the bar sees it (widgets/show_desktop_widget.h). The application tells; an
// eye that moves on its own listens. It carries no words: not who wrote, nor what a password box is for.
class BarEyeFeed {
public:
  enum class News : std::uint8_t {
    // The user touched nothing for a second, and came back.
    Resting,
    Active,
    // A notification that the user sees has come.
    Notice,
    // A password box opened or closed: promptOpen().
    Prompt,
    // Something good: a Focus timer ran to its end, or the battery is full.
    Done,
  };

  void tell(News news) { m_news.emit(news); }
  void setPromptOpen(bool open) {
    if (std::exchange(m_promptOpen, open) != open) {
      tell(News::Prompt);
    }
  }
  [[nodiscard]] bool promptOpen() const noexcept { return m_promptOpen; }

  // The desktop is to be quiet: Do Not Disturb or a Focus, the power saver, a shared or recorded screen.
  void setQuiet(std::function<bool()> quiet) { m_quiet = std::move(quiet); }
  [[nodiscard]] bool quiet() const { return m_quiet && m_quiet(); }

  [[nodiscard]] Signal<News>& news() noexcept { return m_news; }

private:
  Signal<News> m_news;
  std::function<bool()> m_quiet;
  bool m_promptOpen = false;
};
