#include "shell/settings/agents_model.h"

#include <chrono>
#include <nlohmann/json.hpp>
#include <utility>

namespace {
  // How often the history is read again while an agent works.
  constexpr unsigned kHistorySeconds = 5;
  // Twice the width the page shows it at.
  constexpr int kPicturePixels = 480 * 300;
} // namespace

AgentsModel::AgentsModel(Hooks hooks, std::function<void()> changed, std::function<void()> ticked)
    : m_hooks(std::move(hooks)), m_changed(std::move(changed)), m_ticked(std::move(ticked)) {}

AgentsModel::~AgentsModel() { hide(); }

void AgentsModel::show(const std::string& session) {
  if (!m_shown) {
    m_shown = true;
    ++m_visit;
    m_trouble = Trouble::None;
    load();
    syncPictures();
  }
  if (m_session != session) {
    m_session = session;
    m_opened.reset();
    m_openedGone = false;
    m_allShown = false;
    m_openStep.reset();
    if (m_trouble != Trouble::Unreachable) {
      m_trouble = Trouble::None;
    }
    loadSession();
  }
}

void AgentsModel::hide() {
  if (!m_shown) {
    return;
  }
  m_shown = false;
  m_session.clear();
  m_opened.reset();
  m_allShown = false;
  m_openStep.reset();
  m_second.stop();
  if (!std::exchange(m_watched, {}).empty()) {
    m_hooks.pictures({}, 0, nullptr);
  }
  m_picture.clear();
}

void AgentsModel::showAll() {
  m_allShown = true;
  m_changed();
}

void AgentsModel::toggleStep(std::size_t step) {
  m_openStep = m_openStep == step ? std::nullopt : std::optional(step);
  m_changed();
}

void AgentsModel::agentsChanged() {
  if (!m_shown) {
    return;
  }
  // A session began, went on or ended, and Stop also takes a program off the list.
  load();
  loadSession();
  syncPictures();
  // The first one's time and app are updated in place.
  std::vector<agents::Agent> rows;
  for (const agents::Agent* agent : list().active()) {
    rows.push_back(*agent);
    rows.back().since.reset();
  }
  if (!rows.empty()) {
    rows.front().app.clear();
  }
  if (rows != std::exchange(m_rows, rows)) {
    m_changed();
  }
}

void AgentsModel::syncPictures() {
  const auto active = list().active();
  const std::string first = active.empty() ? std::string() : active.front()->id;
  if (first != m_watched) {
    m_watched = first;
    m_picture.clear();
    m_hooks.pictures(first, kPicturePixels, [this](std::string png) {
      m_picture = std::move(png);
      m_ticked();
    });
  }
  if (first.empty()) {
    m_second.stop();
  } else if (!m_second.active()) {
    m_second.startRepeating(std::chrono::seconds(1), [this] {
      m_ticked();
      // The service tells of agents, not of their steps.
      if (++m_seconds % kHistorySeconds == 0) {
        loadHistory();
        loadSession();
      }
    });
  }
}

void AgentsModel::askAlways(const std::string& request, std::function<void(std::string_view)> answered) {
  m_hooks.ask(request, [alive = std::weak_ptr(m_alive), answered = std::move(answered)](std::string_view reply) {
    if (!alive.expired()) {
      answered(reply);
    }
  });
}

void AgentsModel::ask(const std::string& request, std::function<void(std::string_view)> answered) {
  askAlways(request, [this, visit = m_visit, answered = std::move(answered)](std::string_view reply) {
    if (m_shown && visit == m_visit) {
      answered(reply);
    }
  });
}

void AgentsModel::load() {
  ask(R"({"op":"rules"})", [this, turn = ++m_rulesAsked](std::string_view reply) {
    if (turn != m_rulesAsked) {
      return;
    }
    auto rules = agents::parseRules(reply);
    if (!rules) {
      m_trouble = Trouble::Unreachable;
    } else if (m_trouble == Trouble::Unreachable) {
      m_trouble = Trouble::None;
    } else if (rules == m_rules) {
      return;
    }
    m_rules = std::move(rules);
    m_changed();
  });
  loadHistory();
}

void AgentsModel::loadHistory() {
  ask(R"({"op":"history"})", [this, turn = ++m_historyAsked](std::string_view reply) {
    if (turn != m_historyAsked) {
      return;
    }
    auto history = agents::parseHistory(reply);
    const bool unread = !history && !reply.empty();
    if (unread != (m_trouble == Trouble::NotRead) && (unread || m_session.empty())) {
      m_trouble = unread ? Trouble::NotRead : Trouble::None;
      m_changed();
    }
    if (history && history != m_history) {
      m_history = std::move(history);
      m_changed();
    }
  });
}

void AgentsModel::loadSession() {
  if (m_session.empty()) {
    return;
  }
  const std::string request = nlohmann::json{{"op", "history_session"}, {"session", m_session}}.dump();
  ask(request, [this, turn = ++m_sessionAsked](std::string_view reply) {
    if (turn != m_sessionAsked || m_session.empty()) {
      return;
    }
    auto opened = agents::parseSession(reply);
    const bool gone = !opened && agents::notFound(reply);
    if (!opened && !gone) {
      m_trouble = reply.empty() ? Trouble::Unreachable : Trouble::NotRead;
      m_changed();
    } else if (opened != m_opened || gone != m_openedGone) {
      if (m_trouble == Trouble::NotRead) {
        m_trouble = Trouble::None;
      }
      m_opened = std::move(opened);
      m_openedGone = gone;
      m_changed();
    }
  });
}

void AgentsModel::changeRules(const std::string& request) {
  ask(request, [this, turn = ++m_rulesAsked](std::string_view reply) {
    if (auto rules = agents::parseRules(reply)) {
      if (turn != m_rulesAsked) {
        return;
      }
      m_rules = std::move(rules);
      m_trouble = Trouble::None;
    } else {
      m_trouble = reply.empty() ? Trouble::Unreachable : Trouble::NotSaved;
    }
    m_changed(); // also puts a switch back that could not be saved
  });
}

void AgentsModel::setMayAsk(bool on) { changeRules(nlohmann::json{{"op", "set_rules"}, {"may_ask", on}}.dump()); }

void AgentsModel::setStopWhenLocked(bool on) {
  changeRules(nlohmann::json{{"op", "set_rules"}, {"stop_when_locked", on}}.dump());
}

void AgentsModel::askAgain(const std::string& program) {
  changeRules(nlohmann::json{{"op", "forget_program"}, {"program", program}}.dump());
}

void AgentsModel::deleteHistory(const std::string& session, std::function<void()> gone) {
  nlohmann::json request{{"op", "delete_history"}};
  if (!session.empty()) {
    request["session"] = session;
  }
  ask(request.dump(), [this, gone = std::move(gone)](std::string_view reply) {
    if (agents::accepted(reply)) {
      m_trouble = Trouble::None;
      gone();
    } else {
      m_trouble = Trouble::NotDeleted;
    }
    load();
    m_changed();
  });
}
