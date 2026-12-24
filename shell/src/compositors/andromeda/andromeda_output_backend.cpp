#include "compositors/andromeda/andromeda_output_backend.h"

#include "compositors/andromeda/andromeda_runtime.h"
#include "util/string_utils.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

  [[nodiscard]] std::unordered_map<std::string, bool> parseOutputPowerStates(const nlohmann::json& data) {
    std::unordered_map<std::string, bool> states;
    if (!data.is_array()) {
      return states;
    }
    for (const auto& item : data) {
      if (!item.is_object()) {
        continue;
      }
      const auto name = item.find("name");
      const auto power = item.find("powered");
      if (name != item.end()
          && name->is_string()
          && !name->get_ref<const std::string&>().empty()
          && power != item.end()
          && power->is_boolean()) {
        states.emplace(name->get<std::string>(), power->get<bool>());
      }
    }
    return states;
  }

  [[nodiscard]] std::unordered_map<std::string, OutputWorkArea> parseOutputWorkAreas(const nlohmann::json& data) {
    std::unordered_map<std::string, OutputWorkArea> areas;
    if (!data.is_array()) {
      return areas;
    }
    const auto integer = [](const nlohmann::json& object, const char* key) -> std::optional<int> {
      const auto value = object.find(key);
      return value != object.end() && value->is_number_integer() ? std::optional{value->get<int>()} : std::nullopt;
    };
    for (const auto& item : data) {
      if (!item.is_object()) {
        continue;
      }
      const auto name = item.find("name");
      const auto position = item.find("position");
      const auto usable = item.find("usable_area");
      if (name == item.end()
          || !name->is_string()
          || position == item.end()
          || !position->is_object()
          || usable == item.end()
          || !usable->is_object()) {
        continue;
      }
      const auto left = integer(*position, "x");
      const auto top = integer(*position, "y");
      const auto x = integer(*usable, "x");
      const auto y = integer(*usable, "y");
      const auto width = integer(*usable, "width");
      const auto height = integer(*usable, "height");
      if (left && top && x && y && width && height && *width > 0 && *height > 0) {
        areas.emplace(name->get<std::string>(), OutputWorkArea{*x - *left, *y - *top, *width, *height});
      }
    }
    return areas;
  }

} // namespace

AndromedaOutputBackend::AndromedaOutputBackend(compositors::andromeda::AndromedaRuntime& runtime)
    : compositors::andromeda::AndromedaEventHandler(runtime, {"workspaces", "outputs"}) {}

std::optional<std::string> AndromedaOutputBackend::focusedOutputName() const { return m_focusedOutput; }

std::unordered_map<std::string, bool> AndromedaOutputBackend::outputPowerStates() const {
  const auto response = m_runtime.requestCommand("outputs");
  return response ? parseOutputPowerStates(response->at("ok")) : std::unordered_map<std::string, bool>{};
}

void AndromedaOutputBackend::setOutputPowerChangeCallback(std::function<void()> callback) {
  m_outputPowerChangeCallback = std::move(callback);
}

std::unordered_map<std::string, OutputWorkArea> AndromedaOutputBackend::outputWorkAreas() const {
  const auto outputs = m_runtime.commandResult("outputs");
  return outputs ? parseOutputWorkAreas(*outputs) : std::unordered_map<std::string, OutputWorkArea>{};
}

void AndromedaOutputBackend::setOutputWorkAreaChangeCallback(std::function<void()> callback) {
  m_outputWorkAreaChangeCallback = std::move(callback);
}

void AndromedaOutputBackend::handleEvent(std::string_view event, const nlohmann::json& data) {
  if (event == "outputs") {
    auto areas = parseOutputWorkAreas(data);
    if (areas != m_outputWorkAreas) {
      m_outputWorkAreas = std::move(areas);
      if (m_outputWorkAreaChangeCallback) {
        m_outputWorkAreaChangeCallback();
      }
    }
    auto states = parseOutputPowerStates(data);
    if (states != m_outputPowerStates) {
      m_outputPowerStates = std::move(states);
      if (m_outputPowerChangeCallback) {
        m_outputPowerChangeCallback();
      }
    }
    return;
  }
  // Full snapshot: follow the single focused workspace, which names the focused
  // output even when that workspace is empty.
  if (event != "workspaces" || !data.is_array()) {
    return;
  }
  for (const auto& entry : data) {
    if (!entry.is_object() || !entry.value("focused", false)) {
      continue;
    }
    const auto outputIt = entry.find("output");
    if (outputIt != entry.end() && outputIt->is_string()) {
      std::string output = StringUtils::trim(outputIt->get<std::string>());
      if (!output.empty()) {
        m_focusedOutput = std::move(output);
      }
    }
    return;
  }
}

void AndromedaOutputBackend::handleStreamReset() {
  m_focusedOutput.reset();
  // The next snapshot reports them as a change.
  m_outputWorkAreas.clear();
  if (!m_outputPowerStates.empty()) {
    m_outputPowerStates.clear();
    if (m_outputPowerChangeCallback) {
      m_outputPowerChangeCallback();
    }
  }
}

namespace compositors::andromeda {

  bool setOutputPower(AndromedaRuntime& runtime, bool on) { return runtime.requestAction(on ? "dpms-on" : "dpms-off"); }

  bool drivesPhysicalDisplays(const AndromedaRuntime& runtime) {
    const auto response = runtime.requestCommand("outputs");
    if (!response || !response->at("ok").is_array()) {
      return false;
    }
    return std::ranges::any_of(response->at("ok"), [](const nlohmann::json& output) {
      const auto physical = output.is_object() ? output.find("physical") : output.end();
      return physical != output.end() && physical->is_boolean() && physical->get<bool>();
    });
  }

} // namespace compositors::andromeda
