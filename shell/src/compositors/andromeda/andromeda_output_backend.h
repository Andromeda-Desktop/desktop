#pragma once

#include "compositors/andromeda/andromeda_event_handler.h"
#include "compositors/output_backend.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace compositors::andromeda {
  class AndromedaRuntime;
} // namespace compositors::andromeda

// Caches focused output, power and work area changes from the persistent event stream.
// Power decisions and work areas use a fresh snapshot to include what the stream has not yet dispatched.
// The focused workspace names the output even when that workspace is empty.
class AndromedaOutputBackend final : public compositors::andromeda::AndromedaEventHandler {
public:
  explicit AndromedaOutputBackend(compositors::andromeda::AndromedaRuntime& runtime);

  [[nodiscard]] std::optional<std::string> focusedOutputName() const;
  [[nodiscard]] std::unordered_map<std::string, bool> outputPowerStates() const;
  void setOutputPowerChangeCallback(std::function<void()> callback);
  [[nodiscard]] std::unordered_map<std::string, OutputWorkArea> outputWorkAreas() const;
  void setOutputWorkAreaChangeCallback(std::function<void()> callback);

  void handleEvent(std::string_view event, const nlohmann::json& data) override;
  void handleStreamReset() override;

private:
  std::optional<std::string> m_focusedOutput;
  std::unordered_map<std::string, bool> m_outputPowerStates;
  std::function<void()> m_outputPowerChangeCallback;
  std::unordered_map<std::string, OutputWorkArea> m_outputWorkAreas;
  std::function<void()> m_outputWorkAreaChangeCallback;
};

namespace compositors::andromeda {

  [[nodiscard]] bool setOutputPower(AndromedaRuntime& runtime, bool on);

  // True when the compositor reports an output on the DRM backend; false for a headless, nested or agent session, for
  // a compositor that predates the field, and when it gives no reply.
  [[nodiscard]] bool drivesPhysicalDisplays(const AndromedaRuntime& runtime);

} // namespace compositors::andromeda
