#pragma once

#include "system/window_rule_settings.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

class SessionBus;

namespace sdbus {
  class IProxy;
}

// How the compositor tells apps' windows to open (org.andromeda.Compositor1.Apps SetWindowRule, WindowRules): every
// window rule of the user's, kept current, and the one rule per app that Settings and the window menu write.
class WindowRulesService {
public:
  explicit WindowRulesService(SessionBus& bus);
  ~WindowRulesService();
  WindowRulesService(const WindowRulesService&) = delete;
  WindowRulesService& operator=(const WindowRulesService&) = delete;

  // In the order they apply. Empty until the compositor has answered, and with a compositor that has no such rules.
  [[nodiscard]] const std::vector<WindowRuleInfo>& rules() const noexcept { return m_rules; }
  // False until the compositor has answered once.
  [[nodiscard]] bool ready() const noexcept { return m_ready; }
  // What Settings and the window menu set for `appId`, with a change still on its way to the compositor.
  [[nodiscard]] WindowRuleSettings own(const std::string& appId) const;
  // Replaces it; empty settings remove the app's rule. `failed` gets the reason when the compositor refuses.
  void set(const std::string& appId, const WindowRuleSettings& settings, std::function<void(std::string)> failed = {});

  using Listener = std::function<void()>;
  // Runs after rules() changed.
  int addListener(Listener listener);
  void removeListener(int token);

private:
  void refresh(std::function<void()> first = {}); // `first` runs before the listeners hear of the answer
  void notify();
  void settle(const std::string& appId, int asked);

  struct Pending {
    WindowRuleSettings settings;
    int asked = 0;
  };

  std::unique_ptr<sdbus::IProxy> m_apps;
  // SetWindowRule replaces the whole rule, so a second change builds on the first one before the list shows it.
  std::map<std::string, Pending> m_pending;
  int m_asked = 0;
  std::vector<WindowRuleInfo> m_rules;
  bool m_ready = false;
  std::vector<std::pair<int, Listener>> m_listeners;
  int m_nextToken = 1;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
