#pragma once

#include "shell/chrome_transition.h"

#include <algorithm>
#include <memory>
#include <vector>

namespace shell {

  // The live or leaving instance with this transition id, or nullptr.
  template <class List>
  [[nodiscard]] auto* chromeFind(const List& list, ChromeTransition::Id id) noexcept {
    const auto it = std::ranges::find(list, id, [](const auto& instance) { return instance->transitionId; });
    return it == list.end() ? nullptr : it->get();
  }

  // Holds the instances a ChromeTransition retires until its destroy hook calls destroy(id).
  template <class Instance>
  class ChromeLeaving {
  public:
    void add(std::unique_ptr<Instance> instance) { m_items.push_back(std::move(instance)); }

    [[nodiscard]] Instance* find(ChromeTransition::Id id) const noexcept { return chromeFind(m_items, id); }

    // The instance leaves the list before its destructor runs, so a destructor that reaches back here sees a
    // consistent list.
    void destroy(ChromeTransition::Id id) {
      const auto it = std::ranges::find(m_items, id, [](const auto& instance) { return instance->transitionId; });
      if (it == m_items.end()) {
        return;
      }
      const std::unique_ptr<Instance> doomed = std::move(*it);
      m_items.erase(it);
    }

    [[nodiscard]] const std::vector<std::unique_ptr<Instance>>& items() const noexcept { return m_items; }

  private:
    std::vector<std::unique_ptr<Instance>> m_items;
  };

} // namespace shell
