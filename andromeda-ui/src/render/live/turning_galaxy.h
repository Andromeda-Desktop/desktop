#pragma once

#include "render/live/live_art.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace live {

  // Andromeda's own picture, turning: the light of the disc stays, and its dust, its young stars and some 45,000 single
  // stars go round the core, the inner ones faster. Everything lies on the GPU; a frame only names the time.
  class TurningGalaxy final : public Art {
  public:
    [[nodiscard]] static std::shared_ptr<TurningGalaxy> read(const std::filesystem::path& still, int width, int height);

    // Base: what does not turn. Light: the disc without its dust, and how strong the dust is. Turn: the dust, the young
    // stars and the red knots, seen from above.
    enum Layer : std::uint8_t { Base, Light, Turn, LayerCount };

    // One of stars.bin, as the GPU takes it.
    struct Star {
      std::array<std::int16_t, 2> at; // on the disc seen from above, or on the drawing
      std::uint8_t size;
      std::uint8_t kind; // 0: goes round; else it stands in the sky, 254: in a companion galaxy
      std::array<std::uint8_t, 2> luck;
      std::array<std::uint8_t, 4> color; // the cube root of its light
    };
    static_assert(sizeof(Star) == 12);

    void to(double seconds) override;

    // All that moves comes round after six hours, so that the numbers stay exact.
    static constexpr double kRound = 21600.0;
    [[nodiscard]] double seconds() const noexcept { return m_seconds; }
    // A shooting star: from tail to head, in the 3840 x 2160 of the drawing.
    struct Meteor {
      std::array<float, 4> path{};
      float light = 0.0F;
    };
    [[nodiscard]] std::optional<Meteor> meteor() const;

    [[nodiscard]] std::array<Pixels, LayerCount>& layers() const noexcept { return m_layers; }
    // Emptied once they are on the GPU.
    [[nodiscard]] std::vector<Star>& stars() const noexcept { return m_stars; }

  private:
    TurningGalaxy();

    mutable std::array<Pixels, LayerCount> m_layers;
    mutable std::vector<Star> m_stars;
    double m_seconds;
  };

} // namespace live
