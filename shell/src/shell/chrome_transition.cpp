#include "shell/chrome_transition.h"

#include "design_tokens.h"

#include <algorithm>
#include <utility>

namespace shell {

  ChromeOffset chromeEdgeOffset(ChromeEdge edge, float surfaceWidth, float surfaceHeight, float edgeMargin) {
    switch (edge) {
    case ChromeEdge::Top:
      return {0.0F, -(surfaceHeight + edgeMargin)};
    case ChromeEdge::Bottom:
      return {0.0F, surfaceHeight + edgeMargin};
    case ChromeEdge::Left:
      return {-(surfaceWidth + edgeMargin), 0.0F};
    case ChromeEdge::Right:
      return {surfaceWidth + edgeMargin, 0.0F};
    }
    return {};
  }

  ChromeArrivalPlan chromeArrivalPlan(ChromeRole role, bool motionEnabled, bool reduced, float speed) {
    if (!motionEnabled) {
      return {};
    }
    if (reduced) {
      return {.animate = true, .translate = false, .delayMs = 0.0F};
    }
    const float base = static_cast<float>(
        role == ChromeRole::Dock ? Tokens::motionChromeDockDelayMs : Tokens::motionChromeBarDelayMs
    );
    return {.animate = true, .translate = true, .delayMs = speed > 0.0F ? base / speed : base};
  }

  ChromeRetirePlan chromeRetirePlan(bool motionEnabled, bool reduced) {
    if (!motionEnabled) {
      return {};
    }
    return {.animate = true, .translate = !reduced};
  }

  ChromeTransition::ChromeTransition(Hooks hooks) : m_hooks(std::move(hooks)) {}

  ChromeTransition::~ChromeTransition() { dispose(); }

  ChromeTransition::Id ChromeTransition::add(std::uint32_t output) {
    const Id id = m_nextId++;
    const bool motion = m_hooks.motionEnabled && m_hooks.motionEnabled();
    m_records.emplace(id, Record{.output = output, .state = motion ? State::Arriving : State::Resting});
    return id;
  }

  void ChromeTransition::arrived(Id id) {
    if (const auto it = m_records.find(id); it != m_records.end() && it->second.state == State::Arriving) {
      it->second.state = State::Resting;
    }
  }

  void ChromeTransition::retire(Id id) {
    const auto it = m_records.find(id);
    if (it == m_records.end() || it->second.state == State::Retiring) {
      return;
    }
    const bool motion = m_hooks.motionEnabled && m_hooks.motionEnabled();
    if (!motion || !m_hooks.animateOut) {
      destroyNow(id);
      return;
    }
    it->second.state = State::Retiring;
    const std::weak_ptr<int> alive = m_alive;
    const bool started = m_hooks.animateOut(id, [this, alive, id](EndReason) {
      if (alive.expired()) {
        return;
      }
      finish(id);
    });
    if (!started) {
      destroyNow(id);
    }
  }

  void ChromeTransition::retireLive(std::uint32_t output) {
    for (const Id id : live(output)) {
      retire(id);
    }
  }

  void ChromeTransition::forget(Id id) { m_records.erase(id); }

  void ChromeTransition::outputGone(std::uint32_t output) {
    std::vector<Id> retiring;
    std::vector<Id> dropped;
    for (const auto& [id, record] : m_records) {
      if (record.output != output) {
        continue;
      }
      (record.state == State::Retiring ? retiring : dropped).push_back(id);
    }
    for (const Id id : dropped) {
      m_records.erase(id);
    }
    for (const Id id : retiring) {
      destroyNow(id);
    }
  }

  void ChromeTransition::retiringOutputsGone(const std::function<bool(std::uint32_t)>& outputPresent) {
    std::vector<Id> gone;
    for (const auto& [id, record] : m_records) {
      if (record.state == State::Retiring && !outputPresent(record.output)) {
        gone.push_back(id);
      }
    }
    for (const Id id : gone) {
      destroyNow(id);
    }
  }

  void ChromeTransition::flushRetiring() {
    std::vector<Id> retiring;
    for (const auto& [id, record] : m_records) {
      if (record.state == State::Retiring) {
        retiring.push_back(id);
      }
    }
    for (const Id id : retiring) {
      destroyNow(id);
    }
  }

  void ChromeTransition::dispose() {
    flushRetiring();
    m_records.clear();
    m_alive = std::make_shared<int>(0);
    m_hooks = {};
  }

  bool ChromeTransition::contains(Id id) const { return m_records.contains(id); }

  ChromeTransition::State ChromeTransition::state(Id id) const {
    const auto it = m_records.find(id);
    return it == m_records.end() ? State::Resting : it->second.state;
  }

  std::vector<ChromeTransition::Id> ChromeTransition::live(std::uint32_t output) const {
    std::vector<Id> ids;
    for (const auto& [id, record] : m_records) {
      if (record.output == output && record.state != State::Retiring) {
        ids.push_back(id);
      }
    }
    return ids;
  }

  std::size_t ChromeTransition::retiringCount() const {
    return static_cast<std::size_t>(std::ranges::count_if(m_records, [](const auto& entry) {
      return entry.second.state == State::Retiring;
    }));
  }

  void ChromeTransition::finish(Id id) {
    const auto it = m_records.find(id);
    if (it == m_records.end() || it->second.state != State::Retiring) {
      return;
    }
    destroyNow(id);
  }

  void ChromeTransition::destroyNow(Id id) {
    if (m_records.erase(id) == 0) {
      return;
    }
    if (m_hooks.destroy) {
      m_hooks.destroy(id);
    }
  }

} // namespace shell
