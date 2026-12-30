#pragma once

#include "output/output_content.h"
#include "util/tracked.h"

#include <memory>

namespace andromeda {

  struct ModelContext;
  class Output;
  class Workspace;

  // What one output shows: its workspaces, and the windows and layer surfaces on them.
  class ScreenContent final : public OutputContent {
  public:
    ScreenContent(const ModelContext& model, Output& output);
    ~ScreenContent() override;

    void openWorkspaces() override;
    void closeWorkspaces() override;
    [[nodiscard]] WorkspaceGroup* workspaceGroup() const override;

    [[nodiscard]] bool hasFullscreen(const View* ignored) const override;
    [[nodiscard]] bool hasFullscreenOnAnyWorkspace() const override;
    [[nodiscard]] const View* fullscreenShowing() const override;
    [[nodiscard]] std::optional<FullscreenWindow> activeFullscreen() const override;
    [[nodiscard]] TearingWindow tearing() const override;
    [[nodiscard]] std::optional<FocusedWindow> focused() const override;
    void trackAutoHdr(bool on) override;
    [[nodiscard]] bool autoHdrHeld() const override;

    int arrangeLayer(wlr_scene_tree* tree, const wlr_box* fullArea, wlr_box* usableArea, bool exclusive) override;
    void layersArranged() override;
    void usableAreaChanged() override;
    int pollBackdrops() override;
    [[nodiscard]] bool showsNothing() const override;

    void flushArrange() override;
    void refreshReveal() override;
    [[nodiscard]] std::optional<WorkspaceReveal> reveal() const override;
    void abandonReveal() override;
    void sendSlideFrameDone(timespec* now) const override;

    [[nodiscard]] std::optional<LatchWindow> latchWindow(wlr_surface* surface) const override;
    [[nodiscard]] bool showsVideoOrFills(wlr_surface* surface) const override;
    [[nodiscard]] WindowIdentity identityOf(wlr_surface* surface) const override;

    void scaleChanged() override;
    void outputReturned() override;

  private:
    [[nodiscard]] const Workspace* active() const;
    [[nodiscard]] bool showsFullscreen(const View* view) const;
    [[nodiscard]] View* tearingCandidate() const;
    [[nodiscard]] bool autoHdrEligible(const View* view) const;

    const ModelContext& m_model;
    Output& m_output;
    std::unique_ptr<WorkspaceGroup> m_group;
    Ref<View> m_autoHdrOwner;
  };

} // namespace andromeda
