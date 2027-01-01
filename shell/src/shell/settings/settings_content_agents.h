#pragma once

#include <cstdint>
#include <ctime>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

class AgentsModel;
class Flex;
class Node;
class Renderer;

namespace settings {

  // The picture and the time of the agent at work, which change while the page stands.
  struct AgentAtWork {
    std::weak_ptr<const void> shown; // expires with the row
    std::function<void(Renderer&)> update;
  };

  struct SettingsAgentsContext {
    float scale = 1.0F;
    AgentsModel* model = nullptr;
    std::string detail; // of the window: empty or an open session
    std::time_t now = 0;
    std::string stopChord; // of "stop every agent"; empty: no key
    std::function<void()> openShortcuts;
    std::function<void(std::string detail)> openDetail;
    std::function<std::string(const std::string& app)> appName;
    // A picture file; the node is empty while it loads.
    std::function<std::unique_ptr<Node>(const std::string& file, float width, float height)> picture;
    // Asks before the history goes: one session, or all with an empty id.
    std::function<void(const std::string& session)> confirmDelete;
    std::function<void(const std::string& text)> copy;
  };

  namespace agents_page {
    [[nodiscard]] bool owns(std::string_view detail);
    [[nodiscard]] std::string detailOf(const std::string& name, const std::string& session);
    // The session of an open detail; empty for the page itself.
    [[nodiscard]] std::string sessionOf(std::string_view detail);
  } // namespace agents_page

  // The Agents page: what works now, what agents may do, which start without a question, and what each did; or the
  // steps of one session.
  AgentAtWork addSettingsAgents(Flex& content, const SettingsAgentsContext& ctx);

} // namespace settings
