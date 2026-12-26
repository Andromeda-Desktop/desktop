#pragma once

#include "output/display_store.h"
#include "wlr.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace andromeda {

  class Output;

  // Who asked for an apply. Client: an output-management client (Settings). Enable: setOutputEnabled (a bind, the lid).
  // Both save displays.toml and the layout of the connected set. Layout: a saved layout restored on hotplug; it saves
  // nothing.
  // Lid and Turn follow the hardware: the closed lid, and a panel that turns with the computer. They save nothing.
  enum class OutputApplyOrigin : uint8_t { Client, Enable, Layout, Lid, Turn };

  // A panel's turn with the computer; nullopt goes back to the transform its user chose.
  struct OutputTurn {
    Output* output = nullptr;
    std::optional<wl_output_transform> transform;

    bool operator==(const OutputTurn&) const = default;
  };

  // A held panel's enable in a restored layout: the set's choice for when the lid opens, recorded when the apply
  // commits.
  struct HeldOutputEnable {
    std::string name;
    bool enabled = false;
  };

  // One output-management apply between its draw and its commit: the draw runs on the render thread, and the commit,
  // rollback and reply run from its kick.
  struct OutputManagerApply {
    struct RequestedHead {
      wlr_output_configuration_head_v1* head = nullptr;
      Output* output = nullptr;
      bool wasDesktopEnabled = false;
      bool wasMirror = false;
      // The lid held this panel off when the apply started, before any head of it was adopted.
      bool wasLidHeld = false;
      // What the display showed when the apply started; `live` holds the transform its user chose.
      wl_output_transform shownTransform = WL_OUTPUT_TRANSFORM_NORMAL;
      SavedOutput live;
    };
    struct BackendSnapshot {
      wlr_output* output = nullptr;
      bool enabled = false;
      wlr_output_mode* mode = nullptr;
      int width = 0;
      int height = 0;
      int refresh = 0;
      float scale = 1.0F;
      wl_output_transform transform = WL_OUTPUT_TRANSFORM_NORMAL;
      bool adaptiveSyncSupported = false;
      bool adaptiveSyncEnabled = false;
    };
    struct SceneRectDestroy {
      void operator()(wlr_scene_rect* rect) const {
        if (rect != nullptr) {
          wlr_scene_node_destroy(&rect->node);
        }
      }
    };
    using FrameMasks = std::vector<std::unique_ptr<wlr_scene_rect, SceneRectDestroy>>;

    wlr_output_configuration_v1* config = nullptr;
    bool testOnly = false;
    OutputApplyOrigin origin = OutputApplyOrigin::Client;
    std::vector<HeldOutputEnable> heldEnables;
    std::optional<OutputTurn> turn;
    wlr_backend_output_state* states = nullptr;
    size_t statesLen = 0;
    std::vector<RequestedHead> requested;
    wlr_output_swapchain_manager swapchainManager{};
    bool swapchainManagerFinished = false;
    std::vector<BackendSnapshot> snapshots;
    std::vector<wlr_backend_output_state> rollbackStates;
    FrameMasks configuredFrameMasks;
    // Each step draws on the render thread and commits from its kick. Apply commits the new configuration; after a
    // failed commit, RestoreGroup commits the snapshots together, then RestoreDormant restores each output that was
    // off alone (and turns it off again), then, when the group restore failed, RestoreEnabled restores each lit one.
    enum class Step : uint8_t { Apply, RestoreGroup, RestoreDormant, RestoreEnabled };
    // WaitingContext: the step's draw waits for the render thread to return the GL context. Drawing: its draw was
    // submitted and its commit is due.
    enum class Phase : uint8_t { WaitingContext, Drawing };
    Step step = Step::Apply;
    Phase phase = Phase::Drawing;
    // The snapshot RestoreDormant or RestoreEnabled works on.
    size_t restoreIndex = 0;
    // The draw of a RestoreGroup, RestoreDormant or RestoreEnabled step.
    wlr_output_swapchain_manager stepManager{};
    bool stepManagerLive = false;
    wlr_backend_output_state restore{};
    bool restoreLive = false;
    bool commitAttempted = false;
    bool restoredAsGroup = false;
    bool restoredIndividually = true;
    bool ok = false;
  };

} // namespace andromeda
