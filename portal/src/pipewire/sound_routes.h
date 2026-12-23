#pragma once

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xdpu {

  struct SoundPort {
    uint32_t id = 0;
    std::string channel;
  };

  struct SoundNode {
    enum class Role : uint8_t { Other, Playback, Microphone };

    uint32_t id = 0;
    Role role = Role::Other;
    std::string appId;
    std::string processId;
    std::set<std::string> names; // every media.name it had: a tab that changes its title renames only its playback
    std::vector<SoundPort> ports; // Playback: outputs. Microphone: inputs.
  };

  // (output port, input port)
  using SoundLink = std::pair<uint32_t, uint32_t>;

  // A mono end takes every channel; a channel without a counterpart goes to every input.
  inline void linkPorts(const SoundNode& playback, const SoundNode& microphone, std::set<SoundLink>& links) {
    for (const SoundPort& output : playback.ports) {
      const bool paired = std::ranges::contains(microphone.ports, output.channel, &SoundPort::channel);
      for (const SoundPort& input : microphone.ports) {
        if (!paired || input.channel == output.channel) {
          links.emplace(output.id, input.id);
        }
      }
    }
  }

  // What a sharing app's microphone streams hear besides the microphone: every other app's playback, never the call.
  // Firefox names a call's playback and microphone streams alike (the tab title), so there its other tabs are heard
  // too. An app without such a pair does not tell its streams apart, and none of its own playback is linked.
  inline std::set<SoundLink> soundRoutes(const std::vector<SoundNode>& nodes, const std::set<std::string>& sharingApps) {
    std::set<SoundLink> links;
    for (const std::string& app : sharingApps) {
      std::vector<const SoundNode*> microphones;
      std::set<std::string_view> processes;
      std::set<std::string> calls;
      for (const SoundNode& node : nodes) {
        if (node.role == SoundNode::Role::Microphone && node.appId == app) {
          microphones.push_back(&node);
          processes.insert(node.processId);
          calls.insert(node.names.begin(), node.names.end());
        }
      }
      const auto own = [&](const SoundNode& node) {
        return node.appId == app || (!node.processId.empty() && processes.contains(node.processId));
      };
      const auto call = [&](const SoundNode& node) {
        return std::ranges::any_of(node.names, [&](const std::string& name) { return calls.contains(name); });
      };
      const bool namesCalls = std::ranges::any_of(nodes, [&](const SoundNode& node) {
        return node.role == SoundNode::Role::Playback && own(node) && call(node);
      });
      for (const SoundNode& node : nodes) {
        if (node.role != SoundNode::Role::Playback || (own(node) && (!namesCalls || call(node)))) {
          continue;
        }
        for (const SoundNode* microphone : microphones) {
          linkPorts(node, *microphone, links);
        }
      }
    }
    return links;
  }

} // namespace xdpu
