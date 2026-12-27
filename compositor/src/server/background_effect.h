#pragma once

#include <pixman.h>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/types/wlr_compositor.h>
#include <wlr/util/addon.h>
}

struct ext_background_effect_manager_v1_interface;
struct ext_background_effect_surface_v1_interface;

namespace andromeda {

  // Serves ext_background_effect_manager_v1: a client names the region of its surface whose background the
  // compositor blurs. The region is double-buffered and applies with the surface's next commit, also when that one is
  // held.
  class BackgroundEffectManager {
  public:
    explicit BackgroundEffectManager(wl_display* display);
    ~BackgroundEffectManager();

    BackgroundEffectManager(const BackgroundEffectManager&) = delete;
    BackgroundEffectManager& operator=(const BackgroundEffectManager&) = delete;

    // The committed blur region of `surface` in surface-local coordinates; nullptr when it has none.
    [[nodiscard]] const pixman_region32_t* blurRegion(wlr_surface* surface) const;

  private:
    // The region of one surface state, as the client set it.
    struct RegionState {
      pixman_region32_t region{};
      bool set = false;
    };
    // Lives with its surface from the first protocol object on.
    struct Surface {
      wl_resource* resource = nullptr;
      wlr_surface* surface = nullptr;
      wlr_addon addon{};
      wlr_surface_synced synced{};
      RegionState pending{};
      RegionState current{};
      // `current` clipped to the surface size, which can come after the region: the first buffer, a resize.
      pixman_region32_t clipped{};
    };

    static const struct ext_background_effect_manager_v1_interface kManagerImplementation;
    static const struct ext_background_effect_surface_v1_interface kSurfaceImplementation;
    static const wlr_addon_interface kAddonInterface;
    static const wlr_surface_synced_impl kSyncedImplementation;

    static void bind(wl_client* client, void* data, uint32_t version, uint32_t id);
    static void handleManagerDestroy(wl_client* client, wl_resource* resource);
    static void handleGetBackgroundEffect(wl_client* client, wl_resource* resource, uint32_t id, wl_resource* surface);
    static void handleSurfaceDestroy(wl_client* client, wl_resource* resource);
    static void handleSetBlurRegion(wl_client* client, wl_resource* resource, wl_resource* region);
    static void handleSurfaceResourceDestroyed(wl_resource* resource);
    static void moveRegion(void* to, void* from);
    static void handleApplied(wlr_surface_synced* synced);
    static void handleAddonDestroy(wlr_addon* addon);

    wl_global* m_global = nullptr;
  };

} // namespace andromeda
