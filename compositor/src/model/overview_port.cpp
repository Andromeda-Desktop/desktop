#include "model/overview_port.h"

namespace andromeda {

  namespace {
    class NoOverview final : public OverviewPort {
    public:
      [[nodiscard]] bool active() const override { return false; }
      [[nodiscard]] bool inDeckCard(const View* /*view*/) const override { return false; }
      void onViewMapped(View* /*view*/) override {}
      void onViewUnmapped(View* /*view*/, bool /*animateClose*/) override {}
      void onViewPinnedChanged(View* /*view*/) override {}
      void onViewFloatingChanged(View* /*view*/) override {}
      void onViewWorkspaceChanged(View* /*view*/) override {}
      void onViewAttachmentsChanged(View* /*parent*/) override {}
      void onViewPresentationChanged(View* /*view*/) override {}
      void onWorkspaceActivated(WorkspaceGroup* /*group*/) override {}
      void onWorkspaceArranged(Workspace* /*workspace*/) override {}
      void onWorkspaceInventoryChanged(WorkspaceGroup* /*group*/) override {}
      void onDesktopLayerChanged(Output* /*output*/) override {}
      void onDesktopAlone() override {}
      void drawDeckFrame(const Output* /*output*/) override {}
    };
  } // namespace

  OverviewPort& noOverview() {
    static NoOverview port;
    return port;
  }

} // namespace andromeda
