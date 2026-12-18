#pragma once

// A prepared decoder is not permission to modify the previous session.
class GuardedMapOrder {
public:
  [[nodiscard]] bool submit() {
    if (m_phase != Phase::Prepared) return false;
    m_phase = Phase::AwaitingMap;
    return true;
  }
  [[nodiscard]] bool accept(bool compositorAccepted, bool stillCurrent) {
    if (m_phase != Phase::AwaitingMap) return false;
    m_phase = Phase::Terminal;
    return compositorAccepted && stillCurrent;
  }
  void cancel() { m_phase = Phase::Terminal; }
private:
  enum class Phase { Prepared, AwaitingMap, Terminal };
  Phase m_phase = Phase::Prepared;
};
