#pragma once

#include <cstdint>

struct wlr_keyboard;

namespace andromeda {

  // What the parts below InputCapture ask of it.
  class InputCapturePart {
  public:
    InputCapturePart(const InputCapturePart&) = delete;
    InputCapturePart& operator=(const InputCapturePart&) = delete;

    [[nodiscard]] virtual bool active() const = 0;
    [[nodiscard]] virtual uint32_t capabilities() const = 0;

    virtual void addKeyboard(wlr_keyboard* keyboard) = 0;
    virtual void updateKeymap(wlr_keyboard* keyboard) = 0;
    // Compositor escape, locking, and session deactivation stop capture and
    // disarm barriers. A client must explicitly enable its session again.
    virtual void suspend() = 0;

  protected:
    InputCapturePart() = default;
    ~InputCapturePart() = default;
  };

} // namespace andromeda
