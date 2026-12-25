#include "input/screen_reader_rules.h"

#include <algorithm>
#include <utility>

namespace andromeda {

  ReaderAction ReaderLife::fail() {
    m_state = ReaderState::Failed;
    return ReaderAction::GiveUp;
  }

  ReaderAction ReaderLife::advance(ReaderEvent event, std::uint64_t nowMs) {
    if (event == ReaderEvent::Disabled) {
      const bool active = m_state == ReaderState::Starting || m_state == ReaderState::Running;
      m_state = ReaderState::Off;
      m_restarts.clear();
      return active ? ReaderAction::Stop : ReaderAction::None;
    }
    switch (m_state) {
    case ReaderState::Off:
      if (event != ReaderEvent::Enabled) {
        return ReaderAction::None;
      }
      m_state = ReaderState::Starting;
      return ReaderAction::OwnName;
    case ReaderState::Starting:
      switch (event) {
      case ReaderEvent::NameOwned:
        m_state = ReaderState::Running;
        return ReaderAction::Start;
      case ReaderEvent::NotInstalled:
      case ReaderEvent::NameTaken:
      case ReaderEvent::SpawnFailed:
        return fail();
      case ReaderEvent::BusLost:
        return ReaderAction::Stop;
      case ReaderEvent::Enabled:
      case ReaderEvent::Disabled:
      case ReaderEvent::Exited:
        return ReaderAction::None;
      }
      return ReaderAction::None;
    case ReaderState::Running:
      switch (event) {
      case ReaderEvent::Exited:
        std::erase_if(m_restarts, [nowMs](std::uint64_t at) { return nowMs - at >= kRestartWindowMs; });
        if (m_restarts.size() >= kRestarts) {
          return fail();
        }
        m_restarts.push_back(nowMs);
        return ReaderAction::Start;
      case ReaderEvent::NotInstalled:
      case ReaderEvent::SpawnFailed:
        return fail();
      case ReaderEvent::BusLost:
        m_state = ReaderState::Starting;
        return ReaderAction::Stop;
      case ReaderEvent::Enabled:
      case ReaderEvent::Disabled:
      case ReaderEvent::NameOwned:
      case ReaderEvent::NameTaken:
        return ReaderAction::None;
      }
      return ReaderAction::None;
    case ReaderState::Failed:
      return ReaderAction::None;
    }
    return ReaderAction::None;
  }

  void ReaderGrabs::setGrabs(std::vector<std::uint32_t> modifiers, std::vector<ReaderKeystroke> keystrokes) {
    m_modifiers = std::move(modifiers);
    m_keystrokes = std::move(keystrokes);
    m_tap = {};
  }

  void ReaderGrabs::clear() {
    m_watch = false;
    m_grabAll = false;
    setGrabs({}, {});
    for (Held& held : m_held) {
      held.verdict.report = false;
    }
  }

  bool ReaderGrabs::modifier(std::uint32_t keysym) const { return std::ranges::contains(m_modifiers, keysym); }

  bool ReaderGrabs::grabbed(std::uint32_t keysym, std::uint32_t state) const {
    return m_grabAll
        || modifier(keysym)
        || std::ranges::any_of(m_held, [this](const Held& held) { return held.verdict.consume && modifier(held.keysym); })
        || std::ranges::any_of(m_keystrokes, [&](const ReaderKeystroke& stroke) {
             return stroke.keysym == keysym && stroke.state == state;
           });
  }

  ReaderVerdict ReaderGrabs::key(const ReaderKey& key, std::uint32_t tapWindowMs) {
    const auto same = [&key](const Held& held) { return held.source == key.source && held.code == key.code; };
    const auto held = std::ranges::find_if(m_held, same);
    if (!key.pressed) {
      if (held == m_held.end()) {
        return {};
      }
      ReaderVerdict verdict = held->verdict;
      verdict.report = verdict.report && !key.locked;
      if (m_tap.keysym == held->keysym && !m_tap.released && verdict.consume) {
        if (key.timeMs - held->pressMs <= tapWindowMs) {
          m_tap.released = true;
          m_tap.releaseMs = key.timeMs;
        } else {
          m_tap = {};
        }
      }
      m_held.erase(held);
      return verdict;
    }
    if (held != m_held.end()) {
      m_held.erase(held);
    }
    if (key.locked) {
      m_tap = {};
      return {};
    }
    const bool wanted = grabbed(key.keysym, key.state);
    ReaderVerdict verdict{.report = m_watch || wanted, .consume = wanted && !key.reserved};
    if (verdict.consume && modifier(key.keysym)) {
      if (m_tap.keysym == key.keysym && m_tap.released && key.timeMs - m_tap.releaseMs <= tapWindowMs) {
        verdict.consume = false;
        m_tap = {};
      } else {
        verdict.updateState = false;
        m_tap = {.keysym = key.keysym};
      }
    } else {
      m_tap = {};
    }
    m_held.push_back(
        {.source = key.source, .code = key.code, .keysym = key.keysym, .pressMs = key.timeMs, .verdict = verdict}
    );
    return verdict;
  }

  void ReaderGrabs::forget(std::uintptr_t source) {
    std::erase_if(m_held, [source](const Held& held) { return held.source == source; });
  }

} // namespace andromeda
