#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The Get Info permission controls share this state. A retry belongs to a completed,
// denied group in the current edit, not to whatever the controls show later.
class PermissionChangeFeedback {
public:
  struct Group {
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

  void setRecursive(bool recursive) {
    if (busy() || recursive == m_recursive) {
      return;
    }
    m_recursive = recursive;
    for (Group& group : m_groups) {
      m_retryInvalidated = m_retryInvalidated || group.denied;
      group.denied = false;
    }
    if (m_retryInvalidated) {
      m_retryMessage.clear();
    }
  }

  void begin(std::size_t count) {
    m_groups.assign(count, Group{});
    m_pending = count;
    m_changed = false;
    m_retryInvalidated = false;
    m_retryMessage.clear();
  }

  // Return true only on the transition to a settled edit.
  bool finish(std::size_t index, std::string error, bool denied, bool changed) {
    Group& group = m_groups.at(index);
    if (group.finished) {
      return false;
    }
    group = {.error = std::move(error), .denied = denied, .finished = true};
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
  std::size_t m_pending = 0;
  bool m_recursive = false;
  bool m_changed = false;
  bool m_retryInvalidated = false;
  std::optional<std::size_t> m_authorizing;
  std::string m_retryMessage;
};
