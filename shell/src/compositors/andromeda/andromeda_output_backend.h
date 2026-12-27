#pragma once

#include "compositors/andromeda/andromeda_event_handler.h"
#include "compositors/output_backend.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace compositors::andromeda {
  class AndromedaRuntime;
} // namespace compositors::andromeda

// Caches focused output, power and work area changes from the persistent event stream.
// Power decisions use a fresh snapshot to include commands not yet dispatched in the stream.
// The focused workspace names the output even when that workspace is empty.
class AndromedaOutputBackend final : public compositors::andromeda::AndromedaEventHandler {
public:
  explicit AndromedaOutputBackend(compositors::andromeda::AndromedaRuntime& runtime);

  [[nodiscard]] std::optional<std::string> focusedOutputName() const;
  [[nodiscard]] std::unordered_map<std::string, bool> outputPowerStates() const;
  void setOutputPowerChangeCallback(std::function<void()> callback);
  // As the stream last reported them, kept over a stream reset; nullopt before the first report.
  [[nodiscard]] const std::optional<std::unordered_map<std::string, OutputWorkArea>>& outputWorkAreas() const;
  void setOutputWorkAreaChangeCallback(std::function<void()> callback);
  // Asks on the event stream for the areas as of now. `done` runs once outputWorkAreas() holds the answer; without an
  // answer it waits for the one from the next stream.
  void requestOutputWorkAreas(std::function<void()> done);

  void handleEvent(std::string_view event, const nlohmann::json& data) override;
  void handleStreamReset() override;

private:
  void storeOutputWorkAreas(std::unordered_map<std::string, OutputWorkArea> areas);
  void keepUnanswered(std::function<void()> done);

  std::optional<std::string> m_focusedOutput;
  std::unordered_map<std::string, bool> m_outputPowerStates;
  std::function<void()> m_outputPowerChangeCallback;
  std::optional<std::unordered_map<std::string, OutputWorkArea>> m_outputWorkAreas;
  std::function<void()> m_outputWorkAreaChangeCallback;
  std::vector<std::function<void()>> m_unansweredRequests;
  bool m_askOnNextReport = false;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};

namespace compositors::andromeda {

  [[nodiscard]] bool setOutputPower(AndromedaRuntime& runtime, bool on);

  // True when the compositor reports an output on the DRM backend; false for a headless, nested or agent session, for
  // a compositor that predates the field, and when it gives no reply.
  [[nodiscard]] bool drivesPhysicalDisplays(const AndromedaRuntime& runtime);

} // namespace compositors::andromeda
