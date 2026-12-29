#pragma once

#include "model/color_port.h"

#include <memory>

struct wl_global;

namespace andromeda {

  struct PolicyContext;

  class ColorManager final : public ColorPort {
  public:
    explicit ColorManager(const PolicyContext& context);
    ~ColorManager();

    ColorManager(const ColorManager&) = delete;
    ColorManager& operator=(const ColorManager&) = delete;

    [[nodiscard]] bool valid() const;
    [[nodiscard]] wl_global* global() const;
    [[nodiscard]] const wlr_image_description_v1_data* surfaceDescription(wlr_surface* surface) const;
    [[nodiscard]] bool surfaceRequiresHdrOutput(wlr_surface* surface) const;
    [[nodiscard]] const wlr_image_description_v1_data* surfaceTreeHdrDescription(wlr_surface* surface) const override;
    [[nodiscard]] bool registerScene(wlr_scene* scene) override;
    void applySurfaceDescriptionToBuffer(wlr_surface* surface, wlr_scene_buffer* buffer) const override;
    void updatePreferredDescriptions() override;

  private:
    struct Impl;
    const PolicyContext& m_context;
    std::unique_ptr<Impl> m_impl;
  };

} // namespace andromeda
