#include "model/color_port.h"

namespace andromeda {

  namespace {
    class NoColor final : public ColorPort {
    public:
      [[nodiscard]] const wlr_image_description_v1_data*
      surfaceTreeHdrDescription(wlr_surface* /*surface*/) const override {
        return nullptr;
      }
      [[nodiscard]] bool registerScene(wlr_scene* /*scene*/) override { return true; }
      void applySurfaceDescriptionToBuffer(wlr_surface* /*surface*/, wlr_scene_buffer* /*buffer*/) const override {}
      void updatePreferredDescriptions() override {}
    };
  } // namespace

  ColorPort& noColor() {
    static NoColor port;
    return port;
  }

} // namespace andromeda
