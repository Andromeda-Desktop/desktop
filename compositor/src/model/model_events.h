#pragma once

namespace andromeda {

  class Output;
  class WorkspaceGroup;

  // What windows, screens, workspaces and layer surfaces report. Server implements it: IPC, the session file and the
  // waiting replies follow from it. The four list changes are coalesced, so many in one frame send one event.
  class ModelEvents {
  public:
    ModelEvents(const ModelEvents&) = delete;
    ModelEvents& operator=(const ModelEvents&) = delete;

    // A change that crash restore ignores (a title) passes false, so it does not rewrite session.json.
    virtual void windowsChanged(bool sessionChanged) = 0;
    void windowsChanged() { windowsChanged(true); }
    // Layout mode, activation, names and membership.
    virtual void workspacesChanged() = 0;
    virtual void layersChanged() = 0;
    virtual void outputsChanged() = 0;

    // `group` slides, or its slide ended. `nowMsec` is the animation clock of the frame.
    virtual void workspaceSlid(const WorkspaceGroup& group, double nowMsec) = 0;
    virtual void outputFrameEnded(const Output& output) = 0;
    // Configured output work ended on an output.
    virtual void configuredWorkEnded() = 0;
    // A hidden window's commit draws no frame, yet it can answer the last configure a settle waits for.
    virtual void viewCommitted() = 0;
    // A settle input cleared without a commit or a frame.
    virtual void settleInputCleared() = 0;

  protected:
    ModelEvents() = default;
    ~ModelEvents() = default;
  };

} // namespace andromeda
