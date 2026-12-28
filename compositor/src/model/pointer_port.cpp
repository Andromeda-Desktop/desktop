#include "model/pointer_port.h"

namespace andromeda {

  namespace {
    class NoPointer final : public PointerPort {
    public:
      [[nodiscard]] std::optional<PointerPosition> position() const override { return std::nullopt; }
      [[nodiscard]] bool visible() const override { return false; }
      [[nodiscard]] bool isPassthrough() const override { return true; }
      [[nodiscard]] bool isDraggingView(const View* /*view*/) const override { return false; }
      [[nodiscard]] bool isResizingView(const View* /*view*/) const override { return false; }
      [[nodiscard]] bool isResizingWorkspace(const Workspace* /*workspace*/) const override { return false; }
      [[nodiscard]] View* toplevelDragView() const override { return nullptr; }
      [[nodiscard]] wlr_surface* pointedSurface() const override { return nullptr; }
      [[nodiscard]] bool dataDragCarries(const wlr_xdg_toplevel* /*toplevel*/) const override { return false; }
      void viewMapped(View* /*view*/, bool /*tileOnDrop*/) override {}
      void viewUnmapped(View* /*view*/) override {}
      [[nodiscard]] bool grabDependsOn(const View* /*view*/) const override { return false; }
      void beginClientMove(View* /*view*/, wlr_seat_client* /*seatClient*/, uint32_t /*serial*/) override {}
      void beginClientResize(
          View* /*view*/, wlr_seat_client* /*seatClient*/, uint32_t /*serial*/, uint32_t /*edges*/
      ) override {}
      void resetMode() override {}
      void followGrabbedSize() override {}
      void resumeTiledResize(const Workspace* /*workspace*/) override {}
      void flushMotion() override {}
      void windowOpened(View& /*view*/) override {}
      bool warpToView(View& /*view*/) override { return false; }
      void restorePlane() override {}
      bool refreshPointerContents(const Output* /*output*/) override { return false; }
      void clearConstraint() override {}
      void invalidateHoverFocus() override {}
      void refocusAfterSceneChange() override {}
      void refocusAfterWorkspaceSwitch() override {}
      void resumeSceneRefocus() override {}
    };
  } // namespace

  PointerPort& noPointer() {
    static NoPointer port;
    return port;
  }

} // namespace andromeda
