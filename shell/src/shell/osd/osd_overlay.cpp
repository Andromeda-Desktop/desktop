#include "shell/osd/osd_overlay.h"

#include "config/config_service.h"
#include "config/config_types.h"
#include "core/deferred_call.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "shell/announcer.h"
#include "shell/osd/osd_settings.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <regex>
#include <utility>
#include <nlohmann/json.hpp>

OsdContent customOsdContent(std::string icon, std::string value, std::optional<double> progress, bool inactive) {
  return OsdContent{
      .kind = OsdKind::Custom,
      .icon = std::move(icon),
      .value = std::move(value),
      .progress = static_cast<float>(std::clamp(progress.value_or(0.0), 0.0, 1.0)),
      .showProgress = progress.has_value(),
      .inactive = inactive,
  };
}

void OsdOverlay::initialize(ConfigService* config) {
  m_config = config;
  m_lastConfiguredEnabled = m_config == nullptr || osdSettings(m_config->config()).enabled;
}

void OsdOverlay::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::osdEnable, [this](const std::string& args) -> std::string {
    if (!noctalia::ipc::splitWords(args).empty()) {
      return "error: osd-enable takes no arguments\n";
    }
    m_runtimeEnabledOverride = true;
    return "ok\n";
  });
  ipc.bind(noctalia::cli::msg::osdDisable, [this](const std::string& args) -> std::string {
    if (!noctalia::ipc::splitWords(args).empty()) {
      return "error: osd-disable takes no arguments\n";
    }
    m_runtimeEnabledOverride = false;
    return "ok\n";
  });
  ipc.bind(noctalia::cli::msg::osdToggle, [this](const std::string& args) -> std::string {
    if (!noctalia::ipc::splitWords(args).empty()) {
      return "error: osd-toggle takes no arguments\n";
    }
    m_runtimeEnabledOverride = !isEnabled();
    return isEnabled() ? "on\n" : "off\n";
  });
  ipc.bind(noctalia::cli::msg::osdUndo, [this](const std::string& args) -> std::string {
    if (!noctalia::ipc::splitWords(args).empty()) {
      return "error: osd-undo takes no arguments\n";
    }
    return pressUndo() ? "ok\n" : "error: no OSD with Undo is on screen\n";
  });
  ipc.bind(noctalia::cli::msg::osdShow, [this](const std::string& args) -> std::string {
    const std::string input = StringUtils::trim(args);
    if (input.empty()) {
      return "error: osd-show requires <icon> [value] or <json-payload>\n";
    }

    std::string icon;
    std::string value;
    std::optional<double> progress;
    bool inactive = false;

    if (input.front() == '{') {
      const nlohmann::json payload = nlohmann::json::parse(input, nullptr, false);
      if (payload.is_discarded() || !payload.is_object()) {
        return "error: osd-show JSON payload must be an object\n";
      }
      if (const auto it = payload.find("icon"); it != payload.end()) {
        if (!it->is_string()) {
          return "error: osd-show field 'icon' must be a string\n";
        }
        icon = it->get<std::string>();
      }
      if (const auto it = payload.find("value"); it != payload.end()) {
        if (!it->is_string()) {
          return "error: osd-show field 'value' must be a string\n";
        }
        value = it->get<std::string>();
      }
      if (const auto it = payload.find("progress"); it != payload.end()) {
        if (!it->is_number()) {
          return "error: osd-show field 'progress' must be a number\n";
        }
        progress = it->get<double>();
      }
      if (const auto it = payload.find("inactive"); it != payload.end()) {
        if (!it->is_boolean()) {
          return "error: osd-show field 'inactive' must be a boolean\n";
        }
        inactive = it->get<bool>();
      }
    } else {
      const std::size_t split = input.find_first_of(" \t");
      icon = input.substr(0, split);
      if (split != std::string::npos) {
        value = StringUtils::trim(input.substr(split));
        // A level is "NN%" or a decimal 0.0 to 1.0 with a point (strict digits, no hex); other text is a label.
        static const std::regex kPercent(R"(^(\d{1,3}(\.\d+)?)%$)");
        static const std::regex kUnit(R"(^[01]\.\d+$)");
        std::smatch match;
        std::optional<double> level;
        if (std::regex_match(value, match, kPercent)) {
          level = std::stod(match[1].str()) / 100.0;
        } else if (std::regex_match(value, match, kUnit)) {
          level = std::stod(value);
        }
        if (level.has_value() && *level >= 0.0 && *level <= 1.0) {
          progress = *level;
          value = std::to_string(static_cast<int>(std::lround(*level * 100.0))) + "%";
        }
      }
    }

    if (icon.empty()) {
      return "error: osd-show requires a non-empty icon\n";
    }
    show(customOsdContent(std::move(icon), std::move(value), progress, inactive));
    return "ok\n";
  });
}

bool OsdOverlay::isEnabled() const noexcept {
  const bool configuredEnabled = m_config == nullptr || osdSettings(m_config->config()).enabled;
  return m_runtimeEnabledOverride.value_or(configuredEnabled);
}

void OsdOverlay::onConfigReload() {
  const bool configuredEnabled = m_config == nullptr || osdSettings(m_config->config()).enabled;
  if (configuredEnabled != m_lastConfiguredEnabled) {
    m_runtimeEnabledOverride.reset();
    m_lastConfiguredEnabled = configuredEnabled;
  }
}

void OsdOverlay::show(const OsdContent& content) {
  // A key gesture may have fired by accident and changes how every key works, so it is always told.
  if (!m_islandShow || (!isEnabled() && content.kind != OsdKind::Accessibility)) {
    return;
  }
  OsdContent shown = content;
  if (shown.undo) {
    // A press can replace or free the button that was pressed.
    shown.undo = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { (void)pressUndo(); }); };
  }
  // One the island does not take leaves the OSD on screen, and its Undo.
  if (m_islandShow(shown)) {
    m_undo = content.undo;
    Announcer::instance().osd(content);
  }
}

bool OsdOverlay::pressUndo() {
  if (!m_undo || !isVisible()) {
    return false;
  }
  std::exchange(m_undo, {})();
  return true;
}

void OsdOverlay::setIsland(std::function<bool(const OsdContent&)> show, std::function<bool()> visible) {
  m_islandShow = std::move(show);
  m_islandVisible = std::move(visible);
}

bool OsdOverlay::isVisible() const { return m_islandVisible && m_islandVisible(); }
