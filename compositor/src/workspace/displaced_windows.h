#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

struct wl_event_source;

namespace andromeda {

  class Output;
  class Workspace;
  struct DisplacedWorkspace;
  struct ModelContext;

  // Windows and workspaces of an output that left: where they go meanwhile, and how they come home when an output of
  // the same identity returns. Each window carries its own home (View::DisplacedHome); this keeps what no window can,
  // the workspace each missing output showed.
  class DisplacedWindows {
  public:
    explicit DisplacedWindows(const ModelContext& model);
    DisplacedWindows(const DisplacedWindows&) = delete;
    DisplacedWindows& operator=(const DisplacedWindows&) = delete;

    // Moves everything on `source` to `destination`, which may be null. With `joinActive`, views join destination's
    // active workspace instead of separate refuge workspaces, so a mirror shows them.
    void evacuate(Output* source, Output* destination, bool joinActive = false);
    void scheduleRestore();
    // Acquire a temporary destination for an absent workspace, including when a scratchpad return outlives its refuge.
    Workspace*
    refugeFor(const std::shared_ptr<const DisplacedWorkspace>& home, Output* preferred, Output* excluded = nullptr);

  private:
    static void onRestoreIdle(void* data);
    void restore();
    void refresh(Workspace& workspace);

    struct Selection {
      std::string outputName;
      std::string workspaceName;
      size_t workspaceIndex = 0;
      bool workspaceNamed = false;
    };

    const ModelContext& m_model;
    wl_event_source* m_restoreIdle = nullptr;
    // Output objects do not survive physical hotplug, so selected workspaces
    // wait here until the output with the same stable name returns.
    std::vector<Selection> m_selections;
  };

} // namespace andromeda
