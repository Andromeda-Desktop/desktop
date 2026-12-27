#include "shell/settings/display_undo.h"

#include <algorithm>
#include <format>
#include <nlohmann/json.hpp>
#include <optional>

namespace settings {
  namespace {

    // Names from a monitor's EDID can hold any byte; only ASCII is compared and written.
    std::string monitorOf(const OutputHead& head) {
      std::string monitor = std::format("{}|{}|{}", head.make, head.model, head.serialNumber);
      std::ranges::replace_if(monitor, [](char c) { return c < 0x20 || c > 0x7e; }, '?');
      return monitor;
    }

    auto entryFor(const std::vector<DisplayBefore>& list, const std::string& name, const std::string& monitor) {
      return std::ranges::find_if(list, [&](const DisplayBefore& display) {
        return display.config.name == name && display.monitor == monitor;
      });
    }

    std::optional<DisplayBefore> readDisplay(const nlohmann::json& entry) {
      try {
        DisplayBefore display{
            .monitor = entry.at("monitor").get<std::string>(),
            .config = {
                .name = entry.at("name").get<std::string>(),
                .enabled = entry.at("enabled").get<bool>(),
                .x = entry.at("x").get<std::int32_t>(),
                .y = entry.at("y").get<std::int32_t>(),
                .transform = entry.at("transform").get<std::int32_t>(),
                .scale = entry.at("scale").get<double>(),
                .adaptiveSync = entry.at("adaptive_sync").get<bool>(),
                .savedMode = {},
            },
        };
        if (entry.contains("width")) {
          display.config.savedMode = OutputModeValues{
              .width = entry.at("width").get<std::int32_t>(),
              .height = entry.at("height").get<std::int32_t>(),
              .refreshMhz = entry.at("refresh_mhz").get<std::int32_t>(),
          };
        }
        if (entry.contains("mirror")) {
          display.mirrorOf = entry.at("mirror").get<std::string>();
        }
        if (entry.contains("hdr")) {
          display.hdr = entry.at("hdr").get<std::string>();
        }
        const bool sane = !display.config.name.empty()
            && display.config.scale > 0.0
            && display.config.transform >= 0
            && display.config.transform <= 7;
        return sane ? std::optional(std::move(display)) : std::nullopt;
      } catch (const nlohmann::json::exception&) {
        return std::nullopt;
      }
    }

  } // namespace

  DisplayBefore displayBefore(const OutputHead& head) {
    return {.monitor = monitorOf(head), .config = OutputManagement::savedConfig(head)};
  }

  std::vector<DisplayBefore> joinedDisplays(std::vector<DisplayBefore> newer, const std::vector<DisplayBefore>& list) {
    for (const DisplayBefore& display : list) {
      const auto found = entryFor(newer, display.config.name, display.monitor);
      if (found == newer.end()) {
        newer.push_back(display);
        continue;
      }
      DisplayBefore& kept = newer[static_cast<std::size_t>(found - newer.cbegin())];
      if (!kept.mirrorOf) {
        kept.mirrorOf = display.mirrorOf;
      }
      if (!kept.hdr) {
        kept.hdr = display.hdr;
      }
    }
    return newer;
  }

  std::vector<DisplayBefore>
  connectedEntries(const std::vector<DisplayBefore>& list, std::span<const OutputHead> heads) {
    std::vector<DisplayBefore> connected;
    for (const OutputHead& head : heads) {
      if (const auto display = entryFor(list, head.name, monitorOf(head)); display != list.end()) {
        connected.push_back(*display);
      }
    }
    return connected;
  }

  std::vector<OutputHeadConfig>
  connectedDisplays(const std::vector<DisplayBefore>& list, std::span<const OutputHead> heads) {
    std::vector<OutputHeadConfig> connected;
    bool lit = false;
    for (const OutputHead& head : heads) {
      const auto display = entryFor(list, head.name, monitorOf(head));
      if (display == list.end()) {
        lit = lit || head.enabled;
        continue;
      }
      OutputHeadConfig config = display->config;
      if (config.savedMode.has_value()) {
        config.savedMode->headId = head.id; // the same monitor, also after it reconnected
      }
      lit = lit || config.enabled;
      connected.push_back(std::move(config));
    }
    return lit ? connected : std::vector<OutputHeadConfig>{};
  }

  std::string displayUndoText(const std::vector<DisplayBefore>& list) {
    if (list.empty()) {
      return {};
    }
    nlohmann::json entries = nlohmann::json::array();
    for (const auto& [monitor, config, mirrorOf, hdr] : list) {
      nlohmann::json entry{
          {"monitor", monitor},
          {"name", config.name},
          {"enabled", config.enabled},
          {"x", config.x},
          {"y", config.y},
          {"transform", config.transform},
          {"scale", config.scale},
          {"adaptive_sync", config.adaptiveSync},
      };
      if (config.savedMode.has_value()) {
        entry["width"] = config.savedMode->width;
        entry["height"] = config.savedMode->height;
        entry["refresh_mhz"] = config.savedMode->refreshMhz;
      }
      if (mirrorOf) {
        entry["mirror"] = *mirrorOf;
      }
      if (hdr) {
        entry["hdr"] = *hdr;
      }
      entries.push_back(std::move(entry));
    }
    return entries.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
  }

  std::vector<DisplayBefore> readDisplayUndo(std::string_view text) {
    const nlohmann::json entries = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
    std::vector<DisplayBefore> list;
    if (!entries.is_array()) {
      return list;
    }
    for (const nlohmann::json& entry : entries) {
      if (auto display = readDisplay(entry)) {
        list.push_back(std::move(*display));
      }
    }
    return list;
  }

} // namespace settings
