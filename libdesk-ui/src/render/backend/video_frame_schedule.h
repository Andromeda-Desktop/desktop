#pragma once

// Main-thread demand latch. Hidden frames are retained, not consumed or polled.
class VisibleFrameRequest {
public:
  void request() noexcept { m_pending = true; }
  void clear() noexcept { m_pending = m_occludedDemand = false; }
  void observeVisibility(bool visible) noexcept { m_occludedDemand |= m_pending && !visible; }
  bool takeOcclusionRedraw() noexcept {
    const bool result = m_occludedDemand;
    m_occludedDemand = false;
    return result;
  }
  [[nodiscard]] bool ready(bool visible) const noexcept { return visible && m_pending; }
  bool take(bool visible) noexcept {
    if (!ready(visible)) {
      return false;
    }
    m_pending = false;
    return true;
  }

private:
  bool m_pending = false;
  bool m_occludedDemand = false;
};

// A draw can consume mpv's update even if no drawable is presented.
class VideoRedraw {
public:
  void invalidate() noexcept {
    m_dirty = true;
    m_remaining = kRetries;
  }
  [[nodiscard]] bool needed(bool playerFrame) const noexcept { return playerFrame || m_dirty; }
  bool failed() noexcept {
    m_dirty = true;
    if (m_remaining == 0) {
      return false;
    }
    --m_remaining;
    return true;
  }
  void presented() noexcept {
    m_dirty = false;
    m_remaining = kRetries;
  }

private:
  static constexpr unsigned kRetries = 3;
  unsigned m_remaining = kRetries;
  bool m_dirty = false;
};
