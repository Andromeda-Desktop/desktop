#pragma once

#include "settings/window_rule.h"

#include <cstdint>
#include <optional>
#include <utility>

namespace andromeda {

  // One of four size effects applies while a window is alone in its layout. This remembers which one to undo once it is
  // not alone anymore, and the rules it came from.
  class AloneEffect {
  public:
    enum class Action : uint8_t { None, Fullscreen, MaximizeToEdges, Maximize, Width };

    [[nodiscard]] Action action() const { return m_action; }
    [[nodiscard]] bool active() const { return m_action != Action::None; }
    [[nodiscard]] bool maximizes() const { return m_action == Action::Maximize || m_action == Action::MaximizeToEdges; }
    void applied(Action action) { m_action = action; }
    void appliedWidth(double widthBefore) {
      m_action = Action::Width;
      m_widthBefore = widthBefore;
    }
    [[nodiscard]] std::optional<double> widthBefore() const { return m_widthBefore; }
    void undone() {
      m_action = Action::None;
      m_widthBefore.reset();
    }

    // The alone rules of the last pass, so a pass with the same ones changes nothing.
    [[nodiscard]] bool triedLast(const ResolvedWindowRule& rules) const { return m_lastTried == rules; }
    void setTried(ResolvedWindowRule rules) { m_lastTried = std::move(rules); }
    void forgetTried() { m_lastTried = {}; }

    // What the opening configure took from an alone-only rule, so the first pass can take that state over. Never Width.
    [[nodiscard]] Action seed() const { return m_seed; }
    void setSeed(Action seed) { m_seed = seed; }
    void clear() { *this = {}; }

  private:
    Action m_action = Action::None;
    Action m_seed = Action::None;
    ResolvedWindowRule m_lastTried;
    std::optional<double> m_widthBefore;
  };

} // namespace andromeda
