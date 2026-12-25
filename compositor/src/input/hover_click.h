#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace andromeda {

  // The click a rest makes. After one other click it is Left again, unless that one was chosen twice.
  enum class HoverChoice : uint8_t { Left, Right, Double, Drag };

  // Why no count runs: something else has the pointer, or a click would carry held modifiers.
  enum class HoverHold : uint8_t {
    Button, // a button or tablet tip held by hand
    Touch,
    PointerLock,
    Capture,   // the pointer drives another computer
    MouseKey,  // the keypad moves the pointer
    LargeText, // Super and Ctrl are held for the large text
  };

  struct HoverButton {
    uint32_t code = 0; // evdev
    bool down = false;
    bool operator==(const HoverButton&) const = default;
  };

  // The ring shows from this time of a `delay` long count on.
  [[nodiscard]] uint64_t hoverRingStart(uint64_t delay);
  // How full the shown ring is, 0 to 1; with `steps` in four steps.
  [[nodiscard]] double hoverRingFill(uint64_t elapsed, uint64_t delay, bool steps);
  // When the stepped ring next changes, or `delay` when the count runs out first.
  [[nodiscard]] uint64_t hoverRingNextStep(uint64_t elapsed, uint64_t delay);

  // Hover to click: a pointer that rests clicks. Times are monotonic milliseconds, positions logical pixels. The
  // buttons a call returns are sent in order.
  class HoverClick {
  public:
    static constexpr double kRestRadius = 8.0;
    using Buttons = std::vector<HoverButton>;

    struct Count {
      uint64_t since = 0;
      uint64_t delay = 0;
    };

    [[nodiscard]] Buttons configure(bool enabled, int delayMs);
    // The user moved the pointer.
    void moved(double x, double y, uint64_t time);
    // The compositor moved it: nothing counts there until the user moves it.
    void warped(double x, double y);
    [[nodiscard]] Buttons hold(HoverHold hold, bool on, uint64_t time);
    // The count ran out. `onPanel`: the pointer is over the panel.
    [[nodiscard]] Buttons expired(uint64_t time, bool onPanel);
    // While paused only a rest on the panel counts.
    void setOnPanel(bool onPanel) { m_onPanel = onPanel; }
    [[nodiscard]] Buttons choose(HoverChoice choice);
    [[nodiscard]] Buttons togglePause();
    [[nodiscard]] Buttons setLocked(bool locked);
    // The panel's surface is gone: a running count ends; pause, choice and drag stay for the next panel.
    void panelGone();
    // The shell that named the panel is gone.
    [[nodiscard]] Buttons shellGone();
    // A device or the seat is gone: the holds end elsewhere.
    [[nodiscard]] Buttons reset();

    // The count that runs now.
    [[nodiscard]] std::optional<Count> count() const;
    [[nodiscard]] bool enabled() const { return m_enabled; }
    [[nodiscard]] HoverChoice choice() const { return m_choice; }
    [[nodiscard]] bool sticky() const { return m_sticky; }
    [[nodiscard]] bool paused() const { return m_paused; }

  private:
    enum class State : uint8_t {
      Waiting,     // for a move of more than kRestRadius
      Resting,     // the count runs
      Dragging,    // the button is down, waiting for a move
      DragResting, // the button is down, the count to let it go runs
    };

    void anchor();
    // The one place a drag ends without its second rest.
    void release(Buttons& out);
    // Nothing counts again until the pointer moves from where it is.
    void disarm(Buttons& out);
    void spendChoice();

    State m_state = State::Waiting;
    HoverChoice m_choice = HoverChoice::Left;
    bool m_enabled = false;
    bool m_sticky = false;
    bool m_paused = false;
    bool m_locked = false;
    bool m_onPanel = false;
    uint8_t m_holds = 0; // one bit per HoverHold
    uint64_t m_delay = 1000;
    uint64_t m_since = 0;
    double m_x = 0;
    double m_y = 0;
    double m_anchorX = 0;
    double m_anchorY = 0;
  };

} // namespace andromeda
