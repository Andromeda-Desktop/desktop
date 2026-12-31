#pragma once

#include "design_tokens.h"
#include "shell/osk/osk_board.h"
#include "shell/osk/osk_keymap.h"
#include "tokens/osk.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// One key going down or up, with everything a real keyboard event carries. The host feeds it to the same code that
// takes a real keyboard's keys.
struct OskKeyEvent {
  std::uint32_t code = 0; // evdev
  std::uint32_t sym = 0;
  std::uint32_t utf32 = 0;
  std::uint32_t modifiers = 0; // KeyMod
  bool pressed = false;
  bool repeat = false;
  // The layout it was typed in (OskKeymap).
  std::size_t layout = 0;
};

// The on-screen keyboard's keys and their state: fingers down, Shift and the other latches, language, and the page on
// show. It draws nothing (OskView does), and keeps nothing that was typed: only the keys held down right now.
class OskModel {
public:
  using Clock = std::chrono::steady_clock;
  // One finger, or the mouse.
  using Contact = std::int32_t;
  static constexpr Contact kMouse = -1;

  enum class Latch : std::uint8_t {
    Off,
    Once,   // for the next key
    Locked, // until pressed again
  };

  // Every change of the board or a latch asks for a layout; a key going down or up asks for a redraw.
  struct Host {
    std::function<void(const OskKeyEvent&)> key;
    // Types text that no key stands for: an accent, or a sign no layout has.
    std::function<void(std::string_view)> text;
    std::function<void()> hide;
    // Opens the emoji picker.
    std::function<void()> emoji;
    std::function<void()> changed;
  };

  explicit OskModel(OskKeymap& keymap) : m_keymap(keymap) { rebuild(); }

  void setHost(Host host) { m_host = std::move(host); }
  void setBoard(OskDesign design, OskLook look, OskPlace place);
  // The layouts changed: back to English and the letters.
  void keymapChanged();
  // Every finger lifts and every latch clears: the keyboard hides, or the screen locks.
  void reset();
  // The focused field holds a password: no ring shows what is typed.
  void setPrivate(bool secret);
  // The page the focused field asks for; nullopt: no field has the caret. A new field brings its page with it.
  void setField(std::optional<OskPage> page);
  // Back to the focused field's page, the letters without one.
  void showFieldPage();
  // The interface language, whose letters lead the accents.
  void setLanguage(std::string_view language);
  void setDecimal(char32_t sign);

  // Coordinates at scale 1, from the keyboard's top left corner. False: the press is not on a key.
  bool press(Contact contact, float x, float y, Clock::time_point now);
  // The finger moved: it picks a sign on the ring.
  void motion(Contact contact, float x, float y);
  void release(Contact contact);
  // The touch was taken away: the key goes up, and nothing it still had to do is done.
  void cancel(Contact contact);
  [[nodiscard]] bool holds(Contact contact) const noexcept;
  // The contact drags the keyboard by its handle.
  [[nodiscard]] bool moves(Contact contact) const noexcept;

  // The next moment a held key types again or opens its ring. The host calls tick() then.
  [[nodiscard]] std::optional<Clock::time_point> repeatAt() const noexcept;
  void tick(Clock::time_point now);

  [[nodiscard]] const OskBoard& board() const noexcept { return m_board; }
  [[nodiscard]] OskDesign design() const noexcept { return m_in.design; }
  [[nodiscard]] OskLook look() const noexcept { return m_in.look; }
  [[nodiscard]] OskPlace place() const noexcept { return m_in.place; }
  [[nodiscard]] std::size_t layout() const noexcept { return m_layout; }
  [[nodiscard]] const OskKeymap& keymap() const noexcept { return m_keymap; }
  [[nodiscard]] Latch shift() const noexcept { return m_shift.latch; }
  [[nodiscard]] bool caps() const noexcept { return m_caps; }
  [[nodiscard]] OskPage page() const noexcept { return m_in.page; }
  [[nodiscard]] bool lit(const OskKey& key) const noexcept;
  [[nodiscard]] bool held(std::size_t index) const noexcept;
  // What the key types right now, and what it types with Shift the other way.
  [[nodiscard]] OskKeymap::Symbol symbol(const OskKey& key) const;
  [[nodiscard]] OskKeymap::Symbol other(const OskKey& key) const;
  // Ctrl, Alt or Super is on: the next key is a shortcut.
  [[nodiscard]] bool shortcut() const noexcept;
  // Ctrl alone is on: the letters show what they do in most apps.
  [[nodiscard]] bool names() const noexcept {
    return m_ctrl.latch != Latch::Off
        && m_alt.latch == Latch::Off
        && m_super.latch == Latch::Off
        && m_shift.latch == Latch::Off
        && !m_caps;
  }

  // What a held letter offers, in a circle around it: a Devanagari consonant's vowel signs, a Latin letter's accents.
  struct Ring {
    enum class Kind : std::uint8_t {
      VowelSigns, // The letter is typed when the finger goes down; the sign picked follows it.
      Accents,    // The letter waits for the finger to lift; the accent picked takes its place.
    };
    struct Sign {
      // The key that types a vowel sign; an accent goes as text and has none.
      OskKeymap::Position key;
      OskKeymap::Symbol symbol;
    };
    static constexpr const float& kRadius = Tokens::componentOskRingRadius;
    static constexpr const float& kSignRadius = Tokens::componentOskRingSignRadius;
    Kind kind = Kind::VowelSigns;
    Contact contact = 0;
    // The centre, on the board.
    float x = 0.0F;
    float y = 0.0F;
    // Where the finger went down. An accent is picked only once it slid from there: a ring kept on the board lies
    // under the finger of a letter at its edge.
    float fromX = 0.0F;
    float fromY = 0.0F;
    bool slid = false;
    OskKeymap::Symbol letter;
    std::vector<Sign> signs;
    int picked = -1;
  };
  [[nodiscard]] const std::optional<Ring>& ring() const noexcept { return m_ring; }

private:
  // What the key still owes when its finger lifts.
  enum class Owes : std::uint8_t {
    Nothing,
    Release, // it is down
    Letter,  // the whole letter: it waited for its accents
  };
  struct Held {
    Contact contact = 0;
    // On the board; none after the page took the key away.
    std::size_t index = 0;
    // Where the finger went down.
    float x = 0.0F;
    float y = 0.0F;
    OskAction action = OskAction::None;
    // The event that went down or waits; a release sends the same key.
    OskKeyEvent event;
    std::optional<Clock::time_point> repeat;
    std::optional<Clock::time_point> ring;
    Owes owes = Owes::Nothing;
  };
  struct Modifier {
    Latch latch = Latch::Off;
    // Another key went down while a finger held this one: lifting the finger clears it.
    bool chorded = false;
    Clock::time_point pressed{};
  };

  void rebuild();
  // Another page or layout: nothing waiting is typed, and held keys follow the new board.
  void relayout();
  void showPage(OskPage page);
  // No letter and no sign is typed later.
  void drop();
  // A letter that waits for its finger goes out now, so the order of typing is kept.
  void commitWaiting();
  void typeLetter(OskKeyEvent event, const std::optional<Ring>& ring);
  [[nodiscard]] std::optional<Ring> takeRing(Contact contact);
  void changed();
  void act(OskAction action, Clock::time_point now);
  void toggle(Modifier& modifier, Clock::time_point now, bool locks);
  void spendLatches();
  // The board shows what Fn's latch says. Every key keeps its place, so what is held stays held.
  void showFunction();
  void lift(Held& held);
  void openRing(const Held& held);
  void typeSign(const Ring& ring);
  // The ring of a letter, not yet placed; no signs: it has none.
  [[nodiscard]] Ring ringOf(OskKeymap::Symbol letter) const;
  // The layout the next key types in: a shortcut in an alphabet without Latin letters is an English one.
  [[nodiscard]] std::size_t typingLayout() const;
  [[nodiscard]] Modifier* modifier(OskAction action) noexcept;
  [[nodiscard]] bool shifted(OskKeymap::Symbol plain) const;
  [[nodiscard]] std::uint32_t modifiers() const noexcept;

  OskKeymap& m_keymap;
  Host m_host;
  OskBoardInput m_in;
  OskBoard m_board;
  std::vector<Held> m_held;
  std::size_t m_layout = 0;
  Modifier m_shift;
  Modifier m_ctrl;
  Modifier m_alt;
  Modifier m_super;
  // Deck's Fn: it changes the board and is no part of a key event.
  Modifier m_function;
  bool m_caps = false;
  bool m_private = false;
  std::optional<Ring> m_ring;
  std::optional<OskPage> m_field;
  // The letters with a key on the board, and those the user's layouts and the interface language write.
  std::u32string m_shown;
  std::u32string m_preferred;
  std::u32string_view m_languageLetters;
};
