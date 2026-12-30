#include "agents/agent_link.h"

#include "core/log.h"
#include "protocols/xdg_dirs.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

  constexpr Logger kLog("agents");
  constexpr std::size_t kLineCap = 1024 * 1024;
  constexpr std::chrono::milliseconds kDeadline{250};

  std::string_view eventName(AgentLink::Event event) {
    switch (event) {
    case AgentLink::Event::Refuse: return "refuse";
    case AgentLink::Event::Dismiss: return "dismiss";
    case AgentLink::Event::Pause: return "pause";
    case AgentLink::Event::Resume: return "resume";
    case AgentLink::Event::Stop: return "stop";
    }
    std::unreachable();
  }

  // The picture's bytes; the file is the shell's to remove.
  std::string takeFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::string bytes{std::istreambuf_iterator<char>(in), {}};
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return bytes;
  }

} // namespace

AgentLink::AgentLink(std::function<void()> changed) : m_changed(std::move(changed)) {}

bool AgentLink::connect() {
  if (m_fd) {
    return true;
  }
  const std::string runtime = xdg::runtimeDir();
  if (runtime.empty()) {
    return false;
  }
  m_fd = ipc::connectTo(
      runtime + "/andromeda-agentd.sock", std::chrono::steady_clock::now() + kDeadline, SOCK_STREAM | SOCK_NONBLOCK
  );
  if (!m_fd) {
    kLog.warn("the agent service does not answer");
    return false;
  }
  m_reader = std::make_unique<ipc::LineReader>(kLineCap);
  write(R"({"op":"watch_agents"})");
  return static_cast<bool>(m_fd);
}

// Until the service's next list the question is no longer open, so its sheet does not come back.
void AgentLink::answered(const std::string& agent) {
  for (agents::Agent& item : m_list.agents) {
    if (item.id == agent && item.state == agents::State::Asking) {
      item.state = agents::State::None;
    }
  }
}

void AgentLink::send(const std::string& agent, Event event) {
  answered(agent);
  write(nlohmann::json{{"op", "answer"}, {"agent", agent}, {"event", eventName(event)}}.dump());
}

void AgentLink::allow(
    const std::string& agent, agents::Scope scope, const std::vector<std::string>& windows, bool remember
) {
  answered(agent);
  nlohmann::json line{{"op", "answer"}, {"agent", agent}, {"event", "allow"}, {"scope", agents::scopeName(scope)}};
  if (scope == agents::Scope::Windows) {
    line["windows"] = windows;
  }
  if (scope == agents::Scope::Separate && remember) {
    line["remember"] = true;
  }
  write(line.dump());
}

void AgentLink::watch(const std::string& agent, int maxPixels, std::function<void(std::string)> got) {
  m_picture = std::move(got);
  write(nlohmann::json{{"op", "pictures"}, {"agent", agent}, {"max_pixels", maxPixels}}.dump());
}

void AgentLink::unwatch() {
  if (m_picture) {
    m_picture = nullptr;
    write(R"({"op":"pictures","agent":null})");
  }
}

void AgentLink::write(const std::string& line) {
  if (m_fd && !ipc::writeAll(m_fd.get(), line + "\n", std::chrono::steady_clock::now() + kDeadline)) {
    kLog.warn("the agent service stopped reading");
    close();
  }
}

void AgentLink::close() {
  m_fd = {};
  m_reader.reset();
  m_picture = nullptr;
  if (!std::exchange(m_list, {}).agents.empty()) {
    m_changed();
  }
}

void AgentLink::read(const std::string& line) {
  if (std::optional<agents::List> list = agents::parseList(line, std::chrono::steady_clock::now())) {
    m_list = std::move(*list);
    m_changed();
    return;
  }
  const nlohmann::json value = nlohmann::json::parse(line, nullptr, false);
  if (!value.is_object()) {
    kLog.warn("the agent service sent a line that is no JSON object");
    return;
  }
  if (const auto path = value.find("picture"); path != value.end() && path->is_string()) {
    std::string bytes = takeFile(path->get<std::string>());
    if (m_picture && !bytes.empty()) {
      m_picture(std::move(bytes));
    }
  } else if (value.value("ok", true) == false) {
    kLog.warn("the agent service refused an answer: {}", value["error"].dump());
  }
}

void AgentLink::doAddPollFds(std::vector<pollfd>& fds) {
  if (m_fd) {
    fds.push_back({.fd = m_fd.get(), .events = POLLIN, .revents = 0});
  }
}

void AgentLink::dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) {
  if (!m_fd || startIdx >= fds.size() || fds[startIdx].fd != m_fd.get() || fds[startIdx].revents == 0) {
    return;
  }
  (void)m_reader->readFrom(m_fd.get());
  while (m_reader != nullptr) {
    const std::optional<std::string> line = m_reader->nextLine();
    if (!line.has_value()) {
      break;
    }
    read(*line);
  }
  if (m_reader != nullptr && m_reader->state() != ipc::LineReader::State::Reading) {
    close();
  }
}
