#pragma once

#include <optional>

namespace andromeda {

  // What one output's frame freeze does, for a theme switch or a capture still. Recapturing copies over a fade the new
  // freeze stopped. A ThemeNext phase answers a theme freeze after its still.
  enum class FreezePhase {
    Idle,
    ThemeCapturing,
    ThemeRecapturing,
    ThemeHeld,
    ThemeFading,
    StillCapturing,
    StillCapturingThemeNext,
    StillHeld,
    StillHeldThemeNext,
  };
  enum class FreezeEvent { ThemeFreeze, ThemeThaw, TimedOut, FrameTaken, FadeSettled, StillAsked, StillReleased };

  [[nodiscard]] constexpr bool themeCapturingPhase(FreezePhase phase) {
    return phase == FreezePhase::ThemeCapturing || phase == FreezePhase::ThemeRecapturing;
  }
  [[nodiscard]] constexpr bool stillCapturingPhase(FreezePhase phase) {
    return phase == FreezePhase::StillCapturing || phase == FreezePhase::StillCapturingThemeNext;
  }
  [[nodiscard]] constexpr bool stillPhase(FreezePhase phase) {
    return stillCapturingPhase(phase) || phase == FreezePhase::StillHeld || phase == FreezePhase::StillHeldThemeNext;
  }
  // The frame is read back, so everything on screen has to be composited into it.
  [[nodiscard]] constexpr bool freezeReadsFrame(FreezePhase phase) {
    return themeCapturingPhase(phase) || stillPhase(phase);
  }
  // The shell's freeze_frame waits for this output.
  [[nodiscard]] constexpr bool themeFreezeUnanswered(FreezePhase phase) {
    return themeCapturingPhase(phase)
        || phase == FreezePhase::StillCapturingThemeNext
        || phase == FreezePhase::StillHeldThemeNext;
  }

  // Ms until TimedOut; 0: no timer. An output that stops presenting must not block the client: a theme switch goes on
  // without its fade after 200 ms, a still waits for a slow frame up to 2 s. A theme frame is held 1 s at most.
  [[nodiscard]] constexpr int freezeTimerMs(FreezePhase phase) {
    if (themeCapturingPhase(phase)) {
      return 200;
    }
    if (stillCapturingPhase(phase)) {
      return 2000;
    }
    return phase == FreezePhase::ThemeHeld ? 1000 : 0;
  }

  // The next phase, or nothing for an event the phase ignores. TimedOut also stands for a failed theme capture; a still
  // that times out or fails is released as a whole.
  [[nodiscard]] constexpr std::optional<FreezePhase> freezeNext(FreezePhase phase, FreezeEvent event) {
    using enum FreezePhase;
    switch (event) {
    case FreezeEvent::ThemeFreeze:
      switch (phase) {
      case Idle:
        return ThemeCapturing;
      case ThemeFading:
        return ThemeRecapturing;
      case ThemeHeld:
        return ThemeHeld;
      case StillCapturing:
        return StillCapturingThemeNext;
      case StillHeld:
        return StillHeldThemeNext;
      default:
        return std::nullopt;
      }
    case FreezeEvent::ThemeThaw:
      switch (phase) {
      case ThemeHeld:
        return ThemeFading;
      case StillCapturingThemeNext:
        return StillCapturing;
      case StillHeldThemeNext:
        return StillHeld;
      default:
        return std::nullopt;
      }
    case FreezeEvent::TimedOut:
      switch (phase) {
      case ThemeCapturing:
        return Idle;
      case ThemeRecapturing:
      case ThemeHeld:
        return ThemeFading;
      default:
        return std::nullopt;
      }
    case FreezeEvent::FrameTaken:
      switch (phase) {
      case ThemeCapturing:
      case ThemeRecapturing:
        return ThemeHeld;
      case StillCapturing:
        return StillHeld;
      case StillCapturingThemeNext:
        return StillHeldThemeNext;
      default:
        return std::nullopt;
      }
    case FreezeEvent::FadeSettled:
      return phase == ThemeFading ? std::optional{Idle} : std::nullopt;
    case FreezeEvent::StillAsked:
      return phase == Idle ? std::optional{StillCapturing} : std::nullopt;
    case FreezeEvent::StillReleased:
      switch (phase) {
      case StillCapturing:
      case StillHeld:
        return Idle;
      case StillCapturingThemeNext:
      case StillHeldThemeNext:
        return ThemeCapturing;
      default:
        return std::nullopt;
      }
    }
    return std::nullopt;
  }

} // namespace andromeda
