#pragma once

#include "input/large_text.h"
#include "policy/large_text_part.h"
#include "shell_link/desktop_shell.h"

#include <cstdint>
#include <optional>

struct wl_event_source;
struct wlr_keyboard_key_event;

namespace andromeda {

  class Keyboard;
  struct PolicyContext;

  // Joins LargeText to the compositor: the keys and the pointer, the question to the shell and the magnifier's lens.
  // It exists only while large text is on.
  class LargeTextReader final : public LargeTextPart {
  public:
    explicit LargeTextReader(const PolicyContext& context);
    ~LargeTextReader();

    LargeTextReader(const LargeTextReader&) = delete;
    LargeTextReader& operator=(const LargeTextReader&) = delete;

    void key(const Keyboard& source, const wlr_keyboard_key_event& event);
    // A pointer button, tablet tip or tablet button of `source`.
    void button(const void* source, uint32_t code, bool pressed);
    void otherInput();
    // After the cursor moved.
    void pointerMoved();
    void answer(uint32_t serial, bool shown) override;
    // A pointer or tablet is gone, and any button it held.
    void pointerRemoved();
    // Locked, another VT, a keyboard gone, or the setting turned off: the text goes away.
    void reset();
    [[nodiscard]] bool holding() const override { return m_text.holding(); }

  private:
    struct Look {
      LargeText::Place place = LargeText::Place::Blocked;
      DesktopShell::LargeTextSpot spot;
    };

    static int onTimer(void* data);

    [[nodiscard]] Look look() const;
    void run(const LargeText::Change& change, const DesktopShell::LargeTextSpot& spot = {});
    void schedule();

    const PolicyContext& m_context;
    LargeText m_text;
    wl_event_source* m_timer = nullptr; // made when a time is first waited for
    std::optional<uint64_t> m_armed;
  };

} // namespace andromeda
