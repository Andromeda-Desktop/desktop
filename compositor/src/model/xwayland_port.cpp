#include "model/xwayland_port.h"

namespace andromeda {

  namespace {
    class NoXwayland final : public XwaylandPort {
    public:
      NoXwayland() { wl_signal_init(&m_shapeChanged); }

      [[nodiscard]] bool gamesOnly() const override { return false; }
      [[nodiscard]] XwaylandRegion
      region(const wlr_output* /*output*/, int /*layoutX*/, int /*layoutY*/) const override {
        return {};
      }
      [[nodiscard]] XwaylandRegion regionAtX(int /*x*/, int /*y*/) const override { return {}; }
      [[nodiscard]] XwaylandRegion ordinaryRegionAtX(int /*x*/, int /*y*/) const override { return {}; }
      [[nodiscard]] const pixman_region32_t* surfaceShape(wlr_surface* /*surface*/) const override { return nullptr; }
      [[nodiscard]] wl_signal* shapeChanged() const override { return &m_shapeChanged; }
      [[nodiscard]] bool supportsPing(const wlr_xwayland_surface* /*xsurface*/) const override { return false; }
      void noteGameWindow() override {}
      void activateSurface(wlr_xwayland_surface* /*xsurface*/, bool /*activated*/) override {}
      void grantConfigureRequest(
          wlr_xwayland_surface* /*xsurface*/, const wlr_xwayland_surface_configure_event* /*event*/
      ) override {}
      [[nodiscard]] bool killClient(const wlr_xwayland_surface* /*xsurface*/) override { return false; }

    private:
      mutable wl_signal m_shapeChanged{};
    };
  } // namespace

  XwaylandPort& noXwayland() {
    static NoXwayland port;
    return port;
  }

} // namespace andromeda
