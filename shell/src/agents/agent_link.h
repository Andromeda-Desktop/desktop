#pragma once

#include "agents/agent_list.h"
#include "core/poll_source.h"
#include "protocols/ipc_channel.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// The shell's end of the agent service (system/crates/andromeda-agentd): which agents there are, and the user's answers
// to them. The service asks the shell to connect when the first agent comes and closes the stream after the last, so
// there is no socket and no timer while no agent is about.
class AgentLink final : public PollSource {
public:
  enum class Event : std::uint8_t { Refuse, Dismiss, Pause, Resume, TakeOver, Stop };

  explicit AgentLink(std::function<void()> changed);

  // The service has an agent. False when it does not answer.
  bool connect();
  [[nodiscard]] const agents::List& list() const noexcept { return m_list; }

  void send(const std::string& agent, Event event);
  // `windows` only for Scope::Windows, `remember` only for Scope::Separate.
  void allow(const std::string& agent, agents::Scope scope, const std::vector<std::string>& windows, bool remember);

  // Pictures of what the agent sees, at most one a second: `got` gets each PNG. Of several viewers the last one to
  // start gets them, and the one before it again once that one stops.
  void watch(std::string_view viewer, const std::string& agent, int maxPixels, std::function<void(std::string)> got);
  void unwatch(std::string_view viewer);

  // Asks the service for what Settings shows, on a stream of its own: it answers while no agent is about too.
  // `answered` runs once, later, with the reply line; an empty one when there is none.
  void ask(const std::string& request, std::function<void(std::string_view reply)> answered);

  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  struct Viewer {
    std::string name;
    std::string agent;
    int maxPixels = 0;
    std::function<void(std::string)> got;
  };
  struct Question {
    ipc::Fd fd;
    std::unique_ptr<ipc::LineReader> reader;
    std::function<void(std::string_view)> answered;
  };

  void answered(const std::string& agent);
  void askPictures();
  void readAnswers(const std::vector<pollfd>& fds, std::size_t startIdx);
  void write(const std::string& line);
  void close();
  void read(const std::string& line);

  std::function<void()> m_changed;
  ipc::Fd m_fd;
  std::unique_ptr<ipc::LineReader> m_reader;
  agents::List m_list;
  std::vector<Viewer> m_viewers; // the last one gets the pictures
  std::vector<Question> m_questions;
};
