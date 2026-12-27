#pragma once

#include <cmath>
#include <cstdint>
#include <optional>

namespace andromeda {

  // Tells a tap that put the caret in a text field from every other press. A client answers such a tap by enabling its
  // text input or committing it again, before or shortly after the lift; a tap on a button does neither. Times are
  // milliseconds of one monotonic clock.
  class TextFieldTap {
  public:
    static constexpr double kSlop = 12.0;
    static constexpr std::uint64_t kHoldMs = 500;
    static constexpr std::uint64_t kAnswerMs = 400;

    // What presses; the values are dsk_shell_v1.text_input_tap bits.
    enum class Contact : std::uint32_t { Finger = 1, Pen = 2, Pointer = 4 };
    // The press ids of the pen tip and the left button; fingers count from 0.
    static constexpr std::int32_t kPenId = -2;
    static constexpr std::int32_t kPointerId = -3;

    // The Contact bits whose taps count. Another set drops the tap in flight.
    void ask(std::uint32_t contacts) {
      if (contacts != m_asked) {
        m_asked = contacts;
        cancel();
      }
    }

    // True the first time.
    [[nodiscard]] bool penUsed() {
      if (m_penUsed) {
        return false;
      }
      m_penUsed = true;
      return true;
    }

    [[nodiscard]] bool asked(Contact contact) const { return (m_asked & static_cast<std::uint32_t>(contact)) != 0; }

    // Whether text inputs have to be followed so that a tap can be noticed.
    [[nodiscard]] bool follows(bool touchScreen) const {
      return (touchScreen && asked(Contact::Finger)) || (m_penUsed && asked(Contact::Pen)) || asked(Contact::Pointer);
    }

    // `client` only tells clients apart. False when the shell did not ask for this contact.
    bool down(Contact contact, const void* client, std::int32_t id, double x, double y, std::uint64_t now) {
      if (!asked(contact)) {
        return false;
      }
      m_tap.reset();
      if (m_touch.has_value()) {
        // Two fingers scroll or zoom.
        m_touch->id = kNoId;
        return true;
      }
      m_touch = Touch{.client = client, .id = id, .x = x, .y = y, .at = now};
      return true;
    }

    // A press that ends without a lift the client got.
    void drop(std::int32_t id) {
      if (m_touch.has_value() && (m_touch->id == id || m_touch->id == kNoId)) {
        m_touch.reset();
      }
    }

    void motion(std::int32_t id, double x, double y) {
      if (m_touch.has_value() && m_touch->id == id && std::hypot(x - m_touch->x, y - m_touch->y) > kSlop) {
        m_touch->id = kNoId;
      }
    }

    void cancel() {
      m_touch.reset();
      m_tap.reset();
    }

    // The tap moved the keyboard focus to another window, whose field may have had its caret all along.
    void focusMoved() {
      if (m_touch.has_value()) {
        m_touch->focusMoved = true;
      } else if (m_tap.has_value()) {
        m_tap->focusMoved = true;
      }
    }

    // The caret's rows, in the coordinates of down(); unknown when the client does not say.
    struct Field {
      const void* client = nullptr;
      std::optional<double> top = std::nullopt;
      double height = 0.0;
    };

    // True when a tap in that field just ended: `field` is the active text input, if there is one.
    [[nodiscard]] bool up(std::int32_t id, std::uint64_t now, const std::optional<Field>& field) {
      if (!m_touch.has_value()) {
        return false;
      }
      const Touch touch = *m_touch;
      m_touch.reset();
      if (touch.id != id || now - touch.at > kHoldMs) {
        return false;
      }
      m_tap = touch;
      m_tap->at = now;
      return touch.answered && field.has_value() && answers(*field, now);
    }

    // The active text input was enabled or committed. True when that answers a tap.
    [[nodiscard]] bool changed(std::uint64_t now, const Field& field) {
      if (m_touch.has_value()) {
        m_touch->answered = true;
        return false;
      }
      return answers(field, now);
    }

  private:
    static constexpr std::int32_t kNoId = -1;
    static constexpr double kNearCaret = 24.0;

    struct Touch {
      const void* client = nullptr;
      std::int32_t id = kNoId;
      double x = 0.0;
      double y = 0.0;
      std::uint64_t at = 0;
      bool focusMoved = false;
      bool answered = false;
    };

    bool answers(const Field& field, std::uint64_t now) {
      if (!m_tap.has_value() || m_tap->client != field.client || now - m_tap->at > kAnswerMs) {
        return false;
      }
      if (m_tap->focusMoved
          && field.top.has_value()
          && (m_tap->y < *field.top - kNearCaret || m_tap->y > *field.top + field.height + kNearCaret)) {
        return false;
      }
      m_tap.reset();
      return true;
    }

    std::optional<Touch> m_touch;
    std::optional<Touch> m_tap;
    std::uint32_t m_asked = static_cast<std::uint32_t>(Contact::Finger);
    bool m_penUsed = false;
  };

} // namespace andromeda
