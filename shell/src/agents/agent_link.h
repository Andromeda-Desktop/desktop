#pragma once

#include "agents/agent_list.h"
#include "core/poll_source.h"
#include "protocols/ipc_channel.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

// The shell's end of the agent service (system/crates/andromeda-agentd): which agents there are, and the user's answers
// to them. The service asks the shell to connect when the first agent comes and closes the stream after the last, so
// there is no socket and no timer while no agent is about.
class AgentLink final : public PollSource {
public:
  enum class Event : std::uint8_t { Refuse, Dismiss, Pause, Resume, Stop };

  explicit AgentLink(std::function<void()> changed);

  // The service has an agent. False when it does not answer.
  bool connect();
  [[nodiscard]] const agents::List& list() const noexcept { return m_list; }

  void send(const std::string& agent, Event event);
  // `windows` only for Scope::Windows, `remember` only for Scope::Separate.
  void allow(const std::string& agent, agents::Scope scope, const std::vector<std::string>& windows, bool remember);

  // Pictures of what the agent sees, at most one a second, while `on`: `got` gets each PNG.
  void watch(const std::string& agent, int maxPixels, std::function<void(std::string)> got);
  void unwatch();

  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  void answered(const std::string& agent);
  void write(const std::string& line);
  void close();
  void read(const std::string& line);

  std::function<void()> m_changed;
  ipc::Fd m_fd;
  std::unique_ptr<ipc::LineReader> m_reader;
  agents::List m_list;
  std::function<void(std::string)> m_picture;
};
