#pragma once

#include "agents/agent_record.h"
#include "core/timer_manager.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What the Agents page shows: the agents at work, the user's rules and the history, as the agent service has them. It
// asks the service only while the page is on screen.
class AgentsModel {
public:
  struct Hooks {
    std::function<const agents::List&()> list;
    std::function<void(const std::string& agent, bool pause)> pause;
    std::function<void(const std::string& agent)> stop;
    std::function<void()> watch; // opens the card of the agents at work, with the large picture
    // Starts the pictures of one agent; `got` gets each as PNG bytes. An empty id ends them.
    std::function<void(const std::string& agent, int maxPixels, std::function<void(std::string)> got)> pictures;
    std::function<void(const std::string& request, std::function<void(std::string_view reply)> answered)> ask;
  };

  enum class Trouble : std::uint8_t { None, Unreachable, NotRead, NotSaved, NotDeleted };

  // `changed`: draw the page anew. `ticked`: only the picture or the time of the agent at work.
  AgentsModel(Hooks hooks, std::function<void()> changed, std::function<void()> ticked);
  ~AgentsModel();
  AgentsModel(const AgentsModel&) = delete;
  AgentsModel& operator=(const AgentsModel&) = delete;

  // The page is on screen, with one session open or none.
  void show(const std::string& session);
  void hide();
  // The agents at work changed.
  void agentsChanged();

  [[nodiscard]] const agents::List& list() const { return m_hooks.list(); }
  [[nodiscard]] const std::optional<agents::Rules>& rules() const { return m_rules; }
  [[nodiscard]] const std::optional<agents::History>& history() const { return m_history; }
  // The open session; nothing while it loads or once it is deleted.
  [[nodiscard]] const std::optional<agents::SessionSteps>& opened() const { return m_opened; }
  [[nodiscard]] bool openedGone() const { return m_openedGone; }
  [[nodiscard]] const std::string& picture() const { return m_picture; } // PNG of the first agent at work
  [[nodiscard]] Trouble trouble() const { return m_trouble; }
  [[nodiscard]] bool allShown() const { return m_allShown; } // every row of a long list
  void showAll();
  [[nodiscard]] std::optional<std::size_t> openStep() const { return m_openStep; } // whose pictures show
  void toggleStep(std::size_t step);

  void pause(const std::string& agent, bool on) { m_hooks.pause(agent, on); }
  void stop(const std::string& agent) { m_hooks.stop(agent); }
  void watch() { m_hooks.watch(); }
  void setMayAsk(bool on);
  void setStopWhenLocked(bool on);
  void askAgain(const std::string& program);
  // One session, or all with an empty id. `gone` runs once it is.
  void deleteHistory(const std::string& session, std::function<void()> gone);

private:
  void load();
  void loadHistory();
  void loadSession();
  void changeRules(const std::string& request);
  void syncPictures();
  // `answered` does not run once the page is hidden or the model is gone.
  void ask(const std::string& request, std::function<void(std::string_view)> answered);
  void askAlways(const std::string& request, std::function<void(std::string_view)> answered);

  Hooks m_hooks;
  std::function<void()> m_changed;
  std::function<void()> m_ticked;
  std::optional<agents::Rules> m_rules;
  std::optional<agents::History> m_history;
  std::optional<agents::SessionSteps> m_opened;
  bool m_openedGone = false;
  std::string m_session;
  std::string m_watched; // the agent whose pictures come
  std::string m_picture;
  Trouble m_trouble = Trouble::None;
  bool m_allShown = false;
  std::optional<std::size_t> m_openStep;
  std::vector<agents::Agent> m_rows; // the agents as the page draws them
  unsigned m_seconds = 0;
  bool m_shown = false;
  unsigned m_visit = 0;      // counts how often the page came on screen
  unsigned m_rulesAsked = 0; // of several answers only the one to the last question counts
  unsigned m_historyAsked = 0;
  unsigned m_sessionAsked = 0;
  Timer m_second;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
