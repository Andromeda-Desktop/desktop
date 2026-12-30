#pragma once

#include <memory>
#include <optional>

struct wlr_output;

namespace andromeda {

  class ConnectorHdrState;
  class Output;
  class OutputContent;
  struct OutputMode;

  // What an output asks of the rules over all screens and tells them. Server implements it.
  class OutputPolicyPort {
  public:
    OutputPolicyPort(const OutputPolicyPort&) = delete;
    OutputPolicyPort& operator=(const OutputPolicyPort&) = delete;

    // Publishes the live state of every output to the clients that manage them.
    virtual void updateOutputManagerConfig() = 0;
    // A property of `output` that those clients see changed.
    virtual void outputPropertiesChanged(Output& output) = 0;
    // Sends those clients the state of `output` alone.
    virtual void broadcastOutput(Output& output) = 0;
    // Re-evaluate each output's policy after keyboard focus or a dynamic window rule changes.
    virtual void refreshOutputPolicies() = 0;
    // Sends closed to every layer surface on `output`, for an output leaving the desktop for good or to mirror.
    virtual void closeLayerSurfaces(wlr_output* output) = 0;
    virtual void removeOutput(Output* output) = 0;
    // What `output` shows; the output keeps it.
    [[nodiscard]] virtual std::unique_ptr<OutputContent> createOutputContent(Output& output) = 0;
    // True while a closed lid holds this built-in panel off the desktop.
    [[nodiscard]] virtual bool lidHoldsOff(const Output& output) = 0;
    [[nodiscard]] virtual bool initialOutputEnabled(const Output& output) = 0;
    // No output has shown a picture of this session, so what a screen shows is still the login screen's.
    [[nodiscard]] virtual bool awaitingFirstPicture() const = 0;
    // The mode a headless output asked for while it is created.
    [[nodiscard]] virtual const std::optional<OutputMode>& pendingOutputMode() const = 0;
    [[nodiscard]] virtual ConnectorHdrState& connectorHdrState() = 0;

    // Counts configured-state requests: an IPC reply waits for the configured work its request started.
    virtual void noteConfiguredRequest() = 0;
    // An output's configured-state run finished: a sleep may wait for its power-off.
    virtual void noteOutputSettled() = 0;
    // A test asked the next configured commit to fail; the answer clears the request.
    [[nodiscard]] virtual bool takeConfiguredCommitFailure() = 0;

  protected:
    OutputPolicyPort() = default;
    ~OutputPolicyPort() = default;
  };

} // namespace andromeda
