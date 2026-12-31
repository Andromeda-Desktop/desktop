#include "shell_link/clipboard_ask.h"

#include <utility>

namespace andromeda {

  ClipboardAsk::Held ClipboardAsk::take() {
    Held held = std::move(*m_held);
    m_held.reset();
    return held;
  }

  bool ClipboardAsk::refused(const std::string& app, Copy copy) {
    // The question must not change to another program's while the user reaches for its button.
    const bool othersWait = m_held && (app.empty() || m_held->app != app);
    if (othersWait || m_quiet.contains(app)) {
      return false;
    }
    const uint32_t serial = m_serial + 1;
    if (!m_shell.ask(serial, app)) {
      return false;
    }
    m_serial = serial;
    std::optional<Held> old = std::exchange(m_held, Held{.serial = serial, .app = app, .copy = std::move(copy)});
    if (old) {
      old->copy.cancel();
    }
    return true;
  }

  void ClipboardAsk::answer(uint32_t serial, bool allow) {
    if (!m_held || m_held->serial != serial) {
      return;
    }
    const Held held = take();
    if (allow) {
      held.copy.set();
    } else {
      m_quiet.insert(held.app);
      held.copy.cancel();
    }
  }

  void ClipboardAsk::expire() {
    if (m_held) {
      m_quiet.insert(m_held->app);
      drop();
    }
  }

  void ClipboardAsk::drop() {
    if (m_held) {
      const Held held = take();
      held.copy.cancel();
      m_shell.end(held.serial);
    }
  }

  void ClipboardAsk::gone() {
    if (m_held) {
      m_shell.end(take().serial);
    }
  }

  void ClipboardAsk::focused(std::string_view app) {
    m_quiet.erase(std::string(app));
    // Programs without an app have no window of their own to be used again.
    m_quiet.erase(std::string{});
  }

} // namespace andromeda
