#include "window_workspaces.h"

#include <algorithm>
#include <filesystem>
#include <utility>

namespace term {

  void WindowWorkspaces::opened(Window window, std::optional<std::uint64_t> workspace) {
    m_windows.insert_or_assign(window, workspace ? State{Joined{*workspace}} : State{Unjoined{}});
  }

  void WindowWorkspaces::sessionStarted(Window window, std::uint64_t held, const std::string& dir) {
    const auto it = m_windows.find(window);
    if (it == m_windows.end()) return;
    // A session that moved here leaves the waiting list of the window it left, so that window's answer keeps it here.
    for (auto& [other, state] : m_windows) {
      if (auto* joining = std::get_if<Joining>(&state)) std::erase(joining->held, held);
      if (auto* unjoined = std::get_if<Unjoined>(&state)) std::erase(unjoined->held, held);
      if (auto* unsure = std::get_if<Unsure>(&state)) std::erase(unsure->held, held);
    }
    if (auto* joined = std::get_if<Joined>(&it->second)) {
      m_port.setSession(held, joined->id);
      return;
    }
    // Until its new workspace exists, a session that came from another window belongs to none: closing the window it
    // left must not end it.
    m_port.setSession(held, 0);
    if (auto* joining = std::get_if<Joining>(&it->second)) {
      joining->held.push_back(held);
    } else if (auto* unsure = std::get_if<Unsure>(&it->second)) {
      unsure->held.push_back(held);
    } else {
      auto waiting = std::get<Unjoined>(it->second).held;
      waiting.push_back(held);
      const std::filesystem::path root(dir);
      const std::string name = root.filename().empty() ? dir : root.filename().string();
      if (const auto req = m_port.put(name, dir)) {
        it->second = Joining{*req, std::move(waiting)};
      } else {
        it->second = Unjoined{std::move(waiting)};
      }
    }
  }

  void WindowWorkspaces::answered(std::uint32_t req, std::uint64_t id) {
    for (auto& [window, state] : m_windows) {
      if (auto* joining = std::get_if<Joining>(&state); joining != nullptr && joining->req == req) {
        const std::vector<std::uint64_t> waiting = std::move(joining->held);
        state = Joined{id}; // before the sends: one that fails calls disconnected()
        for (const std::uint64_t held : waiting) m_port.setSession(held, id);
        return;
      }
    }
    m_port.close(id); // its window closed while it was being made
  }

  void WindowWorkspaces::lost(std::uint32_t req) {
    for (auto& [window, state] : m_windows) {
      if (auto* joining = std::get_if<Joining>(&state); joining != nullptr && joining->req == req) {
        state = Unjoined{std::move(joining->held)};
        return;
      }
    }
  }

  void WindowWorkspaces::disconnected() {
    for (auto& [window, state] : m_windows) {
      if (const auto* joined = std::get_if<Joined>(&state)) state = Unsure{.id = joined->id, .held = {}};
    }
  }

  void WindowWorkspaces::reconnected(const std::set<std::uint64_t>& ids) {
    // A session that moved here while nothing could be sent leaves its old workspace before that one closes.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> moves;
    for (auto& [window, state] : m_windows) {
      if (auto* unsure = std::get_if<Unsure>(&state)) {
        const std::uint64_t id = unsure->id;
        std::vector<std::uint64_t> started = std::move(unsure->held);
        if (ids.contains(id)) {
          state = Joined{id};
          for (const std::uint64_t held : started) moves.emplace_back(held, id);
        } else {
          state = Unjoined{std::move(started)};
        }
      }
      if (const auto* unjoined = std::get_if<Unjoined>(&state)) {
        for (const std::uint64_t held : unjoined->held) moves.emplace_back(held, 0);
      } else if (const auto* joining = std::get_if<Joining>(&state)) {
        for (const std::uint64_t held : joining->held) moves.emplace_back(held, 0);
      }
    }
    const auto left = std::exchange(m_left, {});
    // Every state is settled by now: a send that fails calls disconnected().
    for (const auto& [held, id] : moves) m_port.setSession(held, id);
    for (const std::uint64_t id : left) {
      if (ids.contains(id)) m_port.close(id);
    }
  }

  void WindowWorkspaces::closed(Window window) {
    const auto it = m_windows.find(window);
    if (it == m_windows.end()) return;
    if (const auto* joined = std::get_if<Joined>(&it->second)) m_port.close(joined->id);
    if (const auto* unsure = std::get_if<Unsure>(&it->second)) m_left.insert(unsure->id);
    m_windows.erase(it);
  }

  std::optional<std::uint64_t> WindowWorkspaces::workspaceOf(Window window) const {
    const auto it = m_windows.find(window);
    if (it == m_windows.end()) return std::nullopt;
    if (const auto* joined = std::get_if<Joined>(&it->second)) return joined->id;
    return std::nullopt;
  }

} // namespace term
