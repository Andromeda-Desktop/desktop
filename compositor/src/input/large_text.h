#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace andromeda {

  // Large text under the pointer: Super and Ctrl held alone ask for the text where the pointer rests. Times are
  // monotonic milliseconds, positions logical pixels.
  class LargeText {
  public:
    static constexpr uint64_t kHoldMs = 150;
    // The pointer rests once it has not moved for this long, which also keeps two questions this far apart.
    static constexpr uint64_t kRestMs = 50;
    static constexpr uint64_t kAnswerMs = 100;

    enum class Key : uint8_t { Super, Control, Other };
    // Where the pointer rests when a question is due.
    enum class Place : uint8_t {
      Window,  // a client the shell can ask
      TextOnly, // a client the shell can ask while a password field has the focus: never magnified
      Picture,  // nothing to ask: magnify
      Blocked,  // the lock screen or a secure surface: nothing at all
    };
    // What the shell is to be told: the text goes away, or a question with this serial.
    struct Change {
      bool end = false;
      uint32_t ask = 0;
    };

    [[nodiscard]] Change key(uintptr_t source, uint32_t code, Key key, bool pressed, uint64_t time);
    [[nodiscard]] Change button(uintptr_t source, uint32_t code, bool pressed, uint64_t time);
    // A scroll, a touch or a gesture.
    [[nodiscard]] Change otherInput();
    void moved(int x, int y, uint64_t time);
    // When expired() has something to do.
    [[nodiscard]] std::optional<uint64_t> wake() const;
    // `place` describes where the pointer is now.
    [[nodiscard]] Change expired(uint64_t time, Place place);
    // `place` as for expired().
    void answer(uint32_t serial, bool shown, Place place);
    // A pointer device is gone and may have taken a held button with it.
    [[nodiscard]] Change buttonsLost(uint64_t time);
    // The releases land elsewhere: nothing counts as held any more.
    [[nodiscard]] Change reset();

    // The picture around the pointer is to be magnified.
    [[nodiscard]] bool magnified() const { return m_view == View::Lens || m_view == View::LensAsked; }
    // Super and Ctrl are held alone.
    [[nodiscard]] bool holding() const { return m_hold == Hold::Armed; }

  private:
    enum class Hold : uint8_t {
      Idle,
      Armed,   // both held alone since m_since
      Spoiled, // something else was used: waits until everything is let go
    };
    enum class View : uint8_t {
      Nothing,
      Asked,     // waiting for the answer
      Card,      // the shell shows the text
      Lens,      // the picture is magnified
      LensAsked, // magnified, waiting for the answer about a new place
    };

    [[nodiscard]] Change settle(bool released, uint64_t time);
    [[nodiscard]] Change end();
    // What shows when the shell has no text for `place`.
    [[nodiscard]] static View fallback(Place place);
    [[nodiscard]] std::optional<uint64_t> due() const;
    [[nodiscard]] bool awaiting() const { return m_view == View::Asked || m_view == View::LensAsked; }

    Hold m_hold = Hold::Idle;
    View m_view = View::Nothing;
    std::map<std::pair<uintptr_t, uint32_t>, Key> m_keys;
    std::set<std::pair<uintptr_t, uint32_t>> m_buttons;
    std::optional<std::pair<int, int>> m_asked; // the place of the last question of this hold
    int m_x = 0;
    int m_y = 0;
    uint64_t m_movedAt = 0;
    uint64_t m_since = 0;
    uint64_t m_deadline = 0;
    uint32_t m_serial = 0;
    bool m_open = false; // the shell was asked and not yet told the end
  };

} // namespace andromeda
