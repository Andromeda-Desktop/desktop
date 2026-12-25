#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace andromeda {

  enum class ReaderState : std::uint8_t { Off, Starting, Running, Failed };

  enum class ReaderEvent : std::uint8_t {
    Enabled,
    Disabled,
    NotInstalled,
    NameTaken,
    NameOwned,
    BusLost,
    SpawnFailed,
    Exited
  };

  // What the owner of the reader does next. Stop ends the reader's process and drops its grabs; GiveUp also turns the
  // setting off and says why.
  enum class ReaderAction : std::uint8_t { None, OwnName, Start, Stop, GiveUp };

  class ReaderLife {
  public:
    static constexpr std::size_t kRestarts = 3;
    static constexpr std::uint64_t kRestartWindowMs = 60'000;

    [[nodiscard]] ReaderAction advance(ReaderEvent event, std::uint64_t nowMs);
    [[nodiscard]] ReaderState state() const { return m_state; }

  private:
    ReaderAction fail();

    ReaderState m_state = ReaderState::Off;
    std::vector<std::uint64_t> m_restarts;
  };

  struct ReaderKeystroke {
    std::uint32_t keysym = 0;
    std::uint32_t state = 0;
  };

  struct ReaderKey {
    std::uintptr_t source = 0; // the keyboard
    std::uint32_t code = 0;
    std::uint32_t keysym = 0;
    std::uint32_t state = 0; // real modifiers in effect before this key
    std::uint32_t timeMs = 0;
    bool pressed = false;
    bool locked = false;
    bool reserved = false; // a way out that no grab takes
  };

  struct ReaderVerdict {
    bool report = false;     // the reader gets a KeyEvent
    bool consume = false;    // no binding and no app sees the key
    bool updateState = true; // false: the key does not change the keyboard's modifiers or locks
  };

  // The grabs of org.freedesktop.a11y.KeyboardMonitor, as mutter applies them: a grabbed modifier pressed twice within
  // the tap window reaches the apps the second time.
  class ReaderGrabs {
  public:
    void watch(bool on) { m_watch = on; }
    void grabAll(bool on) { m_grabAll = on; }
    void setGrabs(std::vector<std::uint32_t> modifiers, std::vector<ReaderKeystroke> keystrokes);
    // The reader is gone. Keys it took stay taken until their release.
    void clear();

    [[nodiscard]] ReaderVerdict key(const ReaderKey& key, std::uint32_t tapWindowMs);
    void forget(std::uintptr_t source);

  private:
    struct Held {
      std::uintptr_t source = 0;
      std::uint32_t code = 0;
      std::uint32_t keysym = 0;
      std::uint32_t pressMs = 0;
      ReaderVerdict verdict;
    };
    // The last lone press of a grabbed modifier, for the double press.
    struct Tap {
      std::uint32_t keysym = 0;
      std::uint32_t releaseMs = 0;
      bool released = false;
    };

    [[nodiscard]] bool modifier(std::uint32_t keysym) const;
    [[nodiscard]] bool grabbed(std::uint32_t keysym, std::uint32_t state) const;

    std::vector<std::uint32_t> m_modifiers;
    std::vector<ReaderKeystroke> m_keystrokes;
    std::vector<Held> m_held;
    Tap m_tap;
    bool m_watch = false;
    bool m_grabAll = false;
  };

} // namespace andromeda
