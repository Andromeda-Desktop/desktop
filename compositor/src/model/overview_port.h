#pragma once

namespace andromeda {

  class Output;
  class View;
  class Workspace;
  class WorkspaceGroup;

  // What windows, screens, workspaces and layer surfaces ask of the overview and tell it. Overview implements it; the
  // calls are direct, so an answer holds for the moment of the call. A closed overview ignores every notice.
  class OverviewPort {
  public:
    OverviewPort(const OverviewPort&) = delete;
    OverviewPort& operator=(const OverviewPort&) = delete;

    // Open, opening, or zooming back in.
    [[nodiscard]] virtual bool active() const = 0;
    // The window shows as part of a Deck card's stored picture, which any change of its look draws again.
    [[nodiscard]] virtual bool inDeckCard(const View* view) const = 0;

    virtual void onViewMapped(View* view) = 0;
    virtual void onViewUnmapped(View* view, bool animateClose) = 0;
    virtual void onViewPinnedChanged(View* view) = 0;
    virtual void onViewFloatingChanged(View* view) = 0;
    virtual void onViewWorkspaceChanged(View* view) = 0;
    // A dialog attached to or left `parent`: its card mirrors the dialogs over the window.
    virtual void onViewAttachmentsChanged(View* parent) = 0;
    // Coalesce card geometry refreshes from view resize animation ticks. Views
    // advance before overlays, so the overview consumes the latest presented
    // size once per frame regardless of how many views resized together.
    virtual void onViewPresentationChanged(View* view) = 0;
    virtual void onWorkspaceActivated(WorkspaceGroup* group) = 0;
    virtual void onWorkspaceArranged(Workspace* workspace) = 0;
    virtual void onWorkspaceInventoryChanged(WorkspaceGroup* group) = 0;
    // A background- or bottom-layer surface on `output` mapped, unmapped, or changed layer: the mirrored stack has
    // to catch up while the real bottom layer is hidden.
    virtual void onDesktopLayerChanged(Output* output) = 0;
    // Only the desktop shows from now on: an open overview goes at once.
    virtual void onDesktopAlone() = 0;
    // Draws the deck cards that wait for a frame, on the frame of the output that shows them.
    virtual void drawDeckFrame(const Output* output) = 0;

  protected:
    OverviewPort() = default;
    ~OverviewPort() = default;
  };

  // Stands in while no overview exists: outputs and windows can live before it and after it.
  [[nodiscard]] OverviewPort& noOverview();

} // namespace andromeda
