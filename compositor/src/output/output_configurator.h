#pragma once

#include "output/output_request.h"
#include "wlr.h"

#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

namespace andromeda {

  class Output;

  struct OutputHeadSnapshot {
    bool wasLidHeld = false;
    SavedOutput live;
  };

  struct AppliedOutputHead {
    wlr_output_configuration_head_v1* head = nullptr;
    Output* output = nullptr;
    bool wasDesktopEnabled = false;
    bool wasMirror = false;
    bool wasLidHeld = false;
    wl_output_transform shownTransform = WL_OUTPUT_TRANSFORM_NORMAL;
    SavedOutput live;
  };

  // Owns the output-management apply in flight, its stage, queue, publication hold, renderer kicks and abort.
  // Policy (lid, turn, session enable choices, layout store and restore) stays behind Policy.
  class OutputConfigurator {
  public:
    class Policy {
    public:
      virtual ~Policy() = default;

      // renderer() is queried per use because GPU context recovery replaces it.
      [[nodiscard]] virtual wlr_backend* backend() const = 0;
      [[nodiscard]] virtual wlr_renderer* renderer() const = 0;
      [[nodiscard]] virtual wlr_output_layout* outputLayout() const = 0;
      [[nodiscard]] virtual Output* outputFromWlr(wlr_output* output) const = 0;
      [[nodiscard]] virtual bool sessionLocked() const = 0;

      // Accounts for a request entering the configurator so IPC waits for configured work to settle.
      virtual void noteRequest() = 0;
      // True when a queued policy request no longer matches live state and is dropped at queue start.
      [[nodiscard]] virtual bool requestStale(const OutputRequest& request) = 0;
      // Materializes a policy request into a wlroots configuration from live state.
      [[nodiscard]] virtual wlr_output_configuration_v1* buildRequest(const OutputRequest& request) const = 0;
      // Captures policy facts for one head before any commit mutates it.
      [[nodiscard]] virtual OutputHeadSnapshot snapshotHead(const Output& output) const = 0;
      // Completion steps 1-7 after a non-test apply commits; `request` is null for client requests.
      virtual void applySucceeded(const OutputRequest* request, std::span<const AppliedOutputHead> requested) = 0;
      // Publishes the current output configuration to clients and IPC once the hold lifts.
      virtual void publish() = 0;
      // Post-completion hook for non-test applies (step 10); `request` is null for client requests.
      virtual void afterApply(const OutputRequest* request, bool ok) = 0;
      // Applies the output part of the active config to every output.
      virtual void applyConfig() = 0;
      // Publishes the display properties after a config that waited was applied; nothing else reports it.
      virtual void waitingConfigApplied() = 0;
      // Notifies configured-work waiters once queue advancement returns (step 11).
      virtual void queueSettled() = 0;
    };

    class PublicationHold {
    public:
      PublicationHold(PublicationHold&& other) noexcept
          : m_owner(std::exchange(other.m_owner, nullptr)), m_previous(other.m_previous) {}
      PublicationHold& operator=(PublicationHold&&) = delete;
      PublicationHold(const PublicationHold&) = delete;
      PublicationHold& operator=(const PublicationHold&) = delete;
      ~PublicationHold() {
        if (m_owner != nullptr) {
          m_owner->m_deferPublication = m_previous;
        }
      }

    private:
      friend class OutputConfigurator;
      PublicationHold(OutputConfigurator& owner, bool previous) : m_owner(&owner), m_previous(previous) {}
      OutputConfigurator* m_owner;
      bool m_previous;
    };

    explicit OutputConfigurator(std::unique_ptr<Policy> policy);
    ~OutputConfigurator();

    OutputConfigurator(const OutputConfigurator&) = delete;
    OutputConfigurator& operator=(const OutputConfigurator&) = delete;

    // False when the configuration fails before its draw; the commit and reply follow the draw's kick.
    bool submitClient(wlr_output_configuration_v1* config, bool testOnly);
    bool submitPolicy(OutputRequest request);

    // Applies the active config's output part now, or once no display change is in flight, queued or being saved: until
    // then the config lacks what the user just changed, and the change would overwrite what the config sets.
    void applyConfig();
    // Applies the config that waited, if nothing holds it up any more. Call after abort(), once the output is gone.
    void applyWaitingConfig();
    // Brackets the write of a finished change to displays.toml, up to the reload that reads it back.
    void saveStarted() { ++m_savesInFlight; }
    void saveEnded() { --m_savesInFlight; }

    [[nodiscard]] bool pending() const { return m_apply != nullptr || !m_queue.empty(); }
    [[nodiscard]] bool configWaiting() const { return m_configWaiting; }
    [[nodiscard]] bool applying() const { return m_apply != nullptr; }
    [[nodiscard]] bool publicationHeld() const { return m_deferPublication; }
    // Saves and restores the single hold flag so nested reloads preserve an apply's hold.
    [[nodiscard]] PublicationHold holdPublication() {
      return PublicationHold(*this, std::exchange(m_deferPublication, true));
    }

    // Fails the apply in flight and queued client requests; call while the departing output is still listed.
    void abort();
    // Cancels pending kicks without completing the apply in flight; teardown leaves clients unanswered.
    void stop();

    void failNextCommit(int stallMs) { m_failNextCommitStallMs = stallMs; }

  private:
    struct Apply;
    using QueuedRequest = std::variant<wlr_output_configuration_v1*, OutputRequest>;

    bool enqueueOrRun(QueuedRequest request, bool testOnly);
    bool run(wlr_output_configuration_v1* config, bool testOnly, std::optional<OutputRequest> policyRequest);
    bool drawStep();
    static void onApplyKick(void* data, bool drawn);
    static void onContextHome(void* data, bool ok);
    void stepDone(bool drawn);
    void continueRestore();
    void finish();
    void complete(Apply& apply);
    void dropStale();
    void startQueue();
    bool buildSceneStates(
        Apply& apply, wlr_output_swapchain_manager& manager, wlr_backend_output_state* pending, size_t pendingLen
    );
    bool commitSceneStates(wlr_backend_output_state* pending, size_t pendingLen);

    std::unique_ptr<Policy> m_policy;
    std::unique_ptr<Apply> m_apply;
    std::deque<QueuedRequest> m_queue;
    bool m_startingQueue = false;
    bool m_deferPublication = false;
    bool m_configWaiting = false;
    int m_savesInFlight = 0;
    bool m_stopping = false;
    int m_failNextCommitStallMs = 0;
  };

} // namespace andromeda
