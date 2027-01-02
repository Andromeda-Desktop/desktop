#pragma once

#include "config/output_selector.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <span>
#include <string>

namespace desktop_widgets {

  inline float widgetContentScale(float baseUiScale) { return std::max(0.01F, baseUiScale); }

  inline std::string outputKey(const WaylandOutput& output) {
    if (!output.connectorName.empty()) {
      return output.connectorName;
    }
    return std::to_string(output.name);
  }

  inline const WaylandOutput* findOutputByKey(const WaylandConnection& wayland, const std::string& key) {
    if (key.empty()) {
      return nullptr;
    }
    for (const auto& output : wayland.outputs()) {
      if (!output.done || output.output == nullptr || !output.hasUsableGeometry()) {
        continue;
      }
      if (outputKey(output) == key) {
        return &output;
      }
    }
    return nullptr;
  }

  struct OutputSelection {
    const WaylandOutput* output = nullptr;
    bool ambiguous = false;
  };

  inline OutputSelection selectOutput(std::span<const WaylandOutput> outputs, const std::string& selector) {
    for (const auto& output : outputs) {
      if (output.done
          && output.output != nullptr
          && output.hasUsableGeometry()
          && (selector.empty() || outputKey(output) == selector)) {
        return {&output, false};
      }
    }

    const WaylandOutput* selected = nullptr;
    for (const auto& output : outputs) {
      if (!output.done || output.output == nullptr || !output.hasUsableGeometry()) {
        continue;
      }
      if (outputMatchesSelector(selector, output)) {
        if (selected != nullptr) {
          return {nullptr, true};
        }
        selected = &output;
      }
    }
    return {selected, false};
  }

  inline const WaylandOutput*
  resolveEffectiveOutput(const WaylandConnection& wayland, const std::string& requestedOutput) {
    return selectOutput(wayland.outputs(), requestedOutput).output;
  }

  inline float outputLogicalWidth(const WaylandOutput& output) {
    return static_cast<float>(std::max(1, output.effectiveLogicalWidth()));
  }

  inline float outputLogicalHeight(const WaylandOutput& output) {
    return static_cast<float>(std::max(1, output.effectiveLogicalHeight()));
  }

} // namespace desktop_widgets
