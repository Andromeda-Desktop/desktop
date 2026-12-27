#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The permission controls of Get Info.
enum class PermissionControl : std::uint8_t { Owner, Group, OwnerAccess, GroupAccess, OthersAccess, Run };

// One press of a control: a user or group id, an Access, or whether running is allowed.
struct PermissionChoice {
  PermissionControl control;
  std::uint32_t value = 0;
  bool recursive = false;
};

// The Get Info permission controls share this state. A retry belongs to a completed,
// denied group in the current edit, not to whatever the controls show later.
class PermissionChangeFeedback {
public:
  struct Group {
    PermissionControl control = PermissionControl::Owner;
    std::string error;
    bool denied = false;
    bool finished = false;
  };

  [[nodiscard]] bool recursive() const { return m_recursive; }
  [[nodiscard]] bool applying() const { return m_pending != 0; }
  [[nodiscard]] bool authorizing() const { return m_authorizing.has_value(); }
  [[nodiscard]] bool busy() const { return applying() || authorizing(); }
  [[nodiscard]] bool changed() const { return m_changed; }
  [[nodiscard]] const std::vector<Group>& groups() const { return m_groups; }
  [[nodiscard]] const std::string& retryMessage() const { return m_retryMessage; }
  [[nodiscard]] bool retryInvalidated() const { return m_retryInvalidated; }
  // The choices made while an edit ran, in the order they will be applied.
  [[nodiscard]] const std::vector<PermissionChoice>& waiting() const { return m_waiting; }
  // Whether this group's change is still on its way.
  [[nodiscard]] bool pending(std::size_t index) const {
    return index < m_groups.size() && (!m_groups[index].finished || m_authorizing == index);
  }

  void setRecursive(bool recursive) {
    if (recursive == m_recursive) {
      return;
    }
    m_recursive = recursive;
    m_scopeChanged = m_scopeChanged || applying();
    for (Group& group : m_groups) {
      m_retryInvalidated = m_retryInvalidated || group.denied;
      group.denied = false;
    }
    if (m_retryInvalidated) {
      m_retryMessage.clear();
    }
  }

  void begin(PermissionControl control, std::size_t count) {
    m_groups.assign(count, Group{.control = control, .error = {}});
    m_pending = count;
    m_changed = false;
    m_scopeChanged = false;
    m_retryInvalidated = false;
    m_retryMessage.clear();
  }

  // As begin(), for a waiting choice: the failures of other controls stay, ahead of the new groups. Returns the
  // former indices of those kept.
  std::vector<std::size_t> follow(PermissionControl control, std::size_t count) {
    std::vector<std::size_t> kept;
    std::vector<Group> groups;
    for (std::size_t i = 0; i < m_groups.size(); ++i) {
      if (!m_groups[i].error.empty() && m_groups[i].control != control) {
        kept.push_back(i);
        groups.push_back(m_groups[i]);
      }
    }
    const bool changed = m_changed && !kept.empty();
    const bool invalidated = m_retryInvalidated && !kept.empty();
    begin(control, count);
    m_groups.insert(m_groups.begin(), groups.begin(), groups.end());
    m_changed = changed;
    m_retryInvalidated = invalidated;
    return kept;
  }

  // A newer choice of the same control replaces the waiting one.
  void wait(PermissionChoice choice) {
    std::erase_if(m_waiting, [&](const PermissionChoice& other) { return other.control == choice.control; });
    m_waiting.push_back(choice);
  }

  // The choice to apply now; nothing while an edit runs.
  std::optional<PermissionChoice> next() {
    if (busy() || m_waiting.empty()) {
      return {};
    }
    const PermissionChoice choice = m_waiting.front();
    m_waiting.erase(m_waiting.begin());
    return choice;
  }

  // Return true only on the transition to a settled edit.
  bool finish(std::size_t index, std::string error, bool denied, bool changed) {
    Group& group = m_groups.at(index);
    if (group.finished) {
      return false;
    }
    // A denial of a scope the checkbox no longer shows is not offered again.
    m_retryInvalidated = m_retryInvalidated || (denied && m_scopeChanged);
    group = {.control = group.control, .error = std::move(error), .denied = denied && !m_scopeChanged, .finished = true};
    m_changed = m_changed || changed;
    return --m_pending == 0;
  }

  [[nodiscard]] std::optional<std::size_t> retry() const {
    if (!busy()) {
      for (std::size_t i = 0; i < m_groups.size(); ++i) {
        if (m_groups[i].denied) {
          return i;
        }
      }
    }
    return {};
  }

  bool beginRetry(std::size_t index) {
    if (retry() != index) {
      return false;
    }
    m_authorizing = index;
    m_retryMessage.clear();
    return true;
  }

  void finishRetry(bool ok, std::string message) {
    if (!m_authorizing) {
      return;
    }
    if (ok) {
      auto& group = m_groups[*m_authorizing];
      group.error.clear();
      group.denied = false;
      m_changed = true;
    }
    m_authorizing.reset();
    m_retryMessage = std::move(message);
  }

private:
  std::vector<Group> m_groups;
  std::vector<PermissionChoice> m_waiting;
  std::size_t m_pending = 0;
  bool m_recursive = false;
  bool m_changed = false;
  bool m_scopeChanged = false;
  bool m_retryInvalidated = false;
  std::optional<std::size_t> m_authorizing;
  std::string m_retryMessage;
};
