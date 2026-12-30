// A client names the blur region of its surface once: it covers no more than the surface, follows its size, and changes
// with the frame it was committed with.
#include "check.h"
#include "surface_client.h"

#include "ext-background-effect-v1-client-protocol.h"
#include "surface/background_effect.h"

#include <array>

namespace {

  ext_background_effect_manager_v1* effects = nullptr;

  constexpr wl_registry_listener kRegistryListener = {
      .global =
          [](void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
            if (std::strcmp(interface, ext_background_effect_manager_v1_interface.name) == 0) {
              effects = static_cast<ext_background_effect_manager_v1*>(
                  wl_registry_bind(registry, name, &ext_background_effect_manager_v1_interface, 1)
              );
              return;
            }
            andromeda::test::Client::bind(data, registry, name, interface, version);
          },
      .global_remove = [](void*, wl_registry*, uint32_t) {},
  };

  struct Fixture {
    andromeda::test::Server server;
    andromeda::BackgroundEffectManager manager{server.display};
    andromeda::test::Client client{server, &kRegistryListener};
    ext_background_effect_surface_v1* effect =
        ext_background_effect_manager_v1_get_background_effect(effects, client.surface);

    void setRegion(int width, int height) {
      wl_region* region = wl_compositor_create_region(client.compositor);
      wl_region_add(region, 0, 0, width, height);
      ext_background_effect_surface_v1_set_blur_region(effect, region);
      wl_region_destroy(region);
    }

    // Width and height of the region the compositor blurs; 0x0 for none.
    [[nodiscard]] std::array<int, 2> blurred() const {
      const pixman_region32_t* region = manager.blurRegion(server.surface);
      return region != nullptr ? std::array{region->extents.x2, region->extents.y2} : std::array{0, 0};
    }
  };

  using Size = std::array<int, 2>;

} // namespace

ANDROMEDA_TEST(aRegionSetBeforeTheFirstBufferFollowsTheSurfaceSize) {
  Fixture fixture;
  fixture.setRegion(1000, 1000);
  fixture.client.map(fixture.client.buffer(2));
  CHECK(fixture.blurred() == Size({2, 2}));
  fixture.client.commit(fixture.client.buffer(5));
  fixture.client.exchange();
  CHECK(fixture.blurred() == Size({5, 5}));
}

ANDROMEDA_TEST(aRegionWaitsForTheFrameItCameWith) {
  Fixture fixture;
  fixture.setRegion(4, 4);
  fixture.client.map(fixture.client.buffer(8));
  CHECK(fixture.blurred() == Size({4, 4}));

  fixture.server.hold = true;
  fixture.setRegion(1000, 6);
  fixture.client.commit(fixture.client.buffer(16));
  fixture.client.exchange();
  CHECK(fixture.blurred() == Size({4, 4}));
  // Queued behind it, one that sets no region and one that does.
  fixture.client.commit();
  fixture.setRegion(1000, 7);
  fixture.client.commit();
  fixture.client.exchange();
  CHECK(fixture.blurred() == Size({4, 4}));

  fixture.server.release();
  CHECK(fixture.blurred() == Size({16, 7}));
}

ANDROMEDA_TEST(aRegionGoesWithItsObjectOnTheNextCommit) {
  Fixture fixture;
  fixture.setRegion(4, 4);
  fixture.client.map(fixture.client.buffer(8));
  ext_background_effect_surface_v1_destroy(fixture.effect);
  fixture.client.exchange();
  CHECK(fixture.blurred() == Size({4, 4}));
  fixture.client.commit();
  fixture.client.exchange();
  CHECK(fixture.blurred() == Size({0, 0}));

  fixture.effect = ext_background_effect_manager_v1_get_background_effect(effects, fixture.client.surface);
  fixture.setRegion(3, 3);
  fixture.client.commit();
  fixture.client.exchange();
  CHECK(fixture.blurred() == Size({3, 3}));
  CHECK_EQ(wl_display_get_error(fixture.client.display), 0);
}

int main() { return RUN_TESTS(); }
