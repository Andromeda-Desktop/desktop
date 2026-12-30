#pragma once

#include <algorithm>
#include <cstdint>

extern "C" {
#include <wlr/backend/session.h>
}

namespace andromeda {

  enum class OutputFrameFollowup {
    None,
    Schedule,
    RetryDelayed,
  };

  [[nodiscard]] inline bool outputFrameAllowed(bool stopping, const wlr_session* session) {
    return !stopping && (session == nullptr || session->active);
  }

  [[nodiscard]] inline OutputFrameFollowup
  outputFrameFollowup(bool stopping, const wlr_session* session, bool commitFailed, bool animationsActive) {
    if (!outputFrameAllowed(stopping, session)) {
      return OutputFrameFollowup::None;
    }
    if (commitFailed) {
      return OutputFrameFollowup::RetryDelayed;
    }
    return animationsActive ? OutputFrameFollowup::Schedule : OutputFrameFollowup::None;
  }

  // Whether a built frame has to be drawn again before its commit: a window is on a plane of its own, and by now
  // someone reads the output's buffer (a capture holds a render lock, or the compositor reads the frame itself). A
  // frame built while they do gives no window a plane.
  [[nodiscard]] inline bool frameLacksWindow(bool planesActive, int captureLocks, bool frameRead) {
    return planesActive && (captureLocks > 0 || frameRead);
  }

  // Delay before the next effect-only frame. 0 follows the output's refresh (schedule immediately); otherwise the
  // interval for max_fps minus the time already elapsed, at least 1 ms so a late timer never spins.
  [[nodiscard]] inline uint64_t effectFrameDelayMs(int maxFps, uint64_t nowMsec, uint64_t lastEffectFrameMsec) {
    if (maxFps <= 0) {
      return 0;
    }
    const auto fps = static_cast<uint64_t>(maxFps);
    // Rounded up so the timer path never exceeds max_fps; a frame another source schedules may land up to 1 ms early.
    const uint64_t interval = (1000 + fps - 1) / fps;
    const uint64_t elapsed = nowMsec > lastEffectFrameMsec ? nowMsec - lastEffectFrameMsec : 0;
    return elapsed >= interval ? 1 : std::max<uint64_t>(1, interval - elapsed);
  }

  // The latest vblank at or before `nowNs` on the cadence of the last presentation: evenly spaced per output, yet
  // never ahead of now. Projecting forward to the next vblank instead would put a slow output's instant up to a whole
  // period ahead of a fast one's; outputs share one animation state, so the fast output would then repeat frames.
  // 0 when nothing predicts it (no presentation yet, or no fixed refresh), so the caller uses now.
  [[nodiscard]] inline uint64_t latestVblankNs(uint64_t nowNs, uint64_t lastPresentNs, uint64_t refreshNs) {
    if (lastPresentNs == 0 || refreshNs == 0) {
      return 0;
    }
    if (lastPresentNs >= nowNs) {
      return lastPresentNs;
    }
    return lastPresentNs + (nowNs - lastPresentNs) / refreshNs * refreshNs;
  }

  // The start of the refresh whose frame shows at the first vblank at or after `targetNs`: content applied before it
  // can show too early, content applied at the target shows a refresh late. The target itself when nothing predicts the
  // vblanks: without a fixed refresh a frame shows as soon as it is built, and a last one older than `staleNs` has
  // drifted, where a late frame is allowed and an early one is not.
  // `flipNs` is the vblank a frame already handed to the display takes, 0 for none: what applies after it shows a
  // refresh later, so the update for that refresh need not wait for the flip and frees the buffer it replaces sooner.
  [[nodiscard]] inline uint64_t frameForTargetNs(
      uint64_t targetNs, uint64_t nowNs, uint64_t lastPresentNs, uint64_t refreshNs, uint64_t staleNs, uint64_t flipNs
  ) {
    // A client takes its target from reported vblanks, and those are a few microseconds off the even cadence.
    constexpr uint64_t kJitterNs = 20'000;
    if (lastPresentNs == 0 || refreshNs == 0 || nowNs > lastPresentNs + staleNs) {
      return targetNs;
    }
    if (targetNs <= lastPresentNs + kJitterNs) {
      return std::min(targetNs, lastPresentNs);
    }
    const uint64_t startNs = lastPresentNs + (targetNs - kJitterNs - lastPresentNs - 1) / refreshNs * refreshNs;
    return flipNs > nowNs && startNs <= flipNs + kJitterNs ? std::min(startNs, nowNs) : startNs;
  }

  // How long until an output that drew nothing gets its next frame event: 0 when the last one is a refresh ago, else
  // the vblank after it, so an output gets at most one per refresh.
  [[nodiscard]] inline uint64_t
  tickDelayNs(uint64_t nowNs, uint64_t lastFrameNs, uint64_t lastPresentNs, uint64_t refreshNs) {
    if (nowNs >= lastFrameNs + refreshNs) {
      return 0;
    }
    const uint64_t vblank = latestVblankNs(nowNs, lastPresentNs, refreshNs);
    const uint64_t due = (vblank != 0 ? vblank : lastFrameNs) + refreshNs;
    return due > nowNs ? due - nowNs : 0;
  }

  // Whether a round of frame callbacks may go out in the refresh that began at `vblankNs`, when the last round went out
  // in the one that began at `lastRoundVblankNs`: one round per refresh, so a client that draws a frame per callback
  // draws one per refresh. A refresh's start is predicted until its flip reports it, and the report is a little off the
  // prediction, so two starts less than half a refresh apart are one refresh. Without a known start every frame sends.
  [[nodiscard]] inline bool frameDoneRoundDue(uint64_t vblankNs, uint64_t lastRoundVblankNs, uint64_t refreshNs) {
    if (vblankNs == 0 || lastRoundVblankNs == 0 || refreshNs == 0) {
      return true;
    }
    const uint64_t apart = vblankNs > lastRoundVblankNs ? vblankNs - lastRoundVblankNs : lastRoundVblankNs - vblankNs;
    return apart >= refreshNs / 2;
  }

  // The rounds of frame callbacks an output sent. A frame that asks to tear always sends, and its round counts for its
  // refresh whether or not its flip then tears.
  struct FrameDoneRounds {
    uint64_t lastVblankNs = 0;

    [[nodiscard]] bool send(uint64_t vblankNs, uint64_t refreshNs, bool tearing) {
      if (!tearing && !frameDoneRoundDue(vblankNs, lastVblankNs, refreshNs)) {
        return false;
      }
      lastVblankNs = vblankNs;
      return true;
    }
  };

  // Every other refresh of an output, for a client that redraws at half its rate. Two with opposite `on` never share a
  // refresh. An output under variable refresh can draw twice in a moment, and its frame reports itself twice with one
  // time: neither ends a turn.
  struct HalfRateTurns {
    bool on = false;
    uint64_t lastFrameNs = 0;

    [[nodiscard]] bool take(uint64_t frameNs, uint64_t refreshNs) {
      if (frameNs == lastFrameNs) {
        return on;
      }
      if (!frameDoneRoundDue(frameNs, lastFrameNs, refreshNs)) {
        return false;
      }
      lastFrameNs = frameNs;
      on = !on;
      return on;
    }
  };

  // How far a motion that starts from rest moves in the first frame drawn, ms: one refresh of `refreshNs`, or of the
  // mode's `refreshMhz` while the output's own cadence is unknown, as under variable refresh. 0 when neither is known.
  [[nodiscard]] inline double firstFrameStepMs(uint64_t refreshNs, int refreshMhz) {
    if (refreshNs > 0) {
      return static_cast<double>(refreshNs) / 1e6;
    }
    return refreshMhz > 0 ? 1e6 / refreshMhz : 0.0;
  }

  // An asynchronous page flip can pass the backend test and still fail at commit time. The generic frame retry must
  // submit one fresh regular state before another asynchronous attempt, otherwise a backend rejection can become a
  // self-sustaining retry loop.
  class TearingCommitRecovery {
  public:
    [[nodiscard]] bool requestTearing(bool eligible) const { return eligible && !m_regularCommitPending; }
    [[nodiscard]] bool regularCommitPending() const { return m_regularCommitPending; }

    void recordCommit(bool requestedTearing, bool succeeded) {
      if (requestedTearing && !succeeded) {
        m_regularCommitPending = true;
      } else if (!requestedTearing && succeeded) {
        m_regularCommitPending = false;
      }
    }

    void forceRegularCommit() { m_regularCommitPending = true; }

    void reset() { m_regularCommitPending = false; }

  private:
    bool m_regularCommitPending = false;
  };

} // namespace andromeda
