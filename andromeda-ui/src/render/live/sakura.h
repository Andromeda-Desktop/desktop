#pragma once

#include "render/core/mat3.h"
#include "render/live/live_art.h"
#include "render/live/wind.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <random>
#include <vector>

namespace live {

  // Branches of a blossoming cherry before a far row of others, by day or by night. One wind bends the boughs and
  // carries the petals. The layers lie on the GPU; a frame only moves a coarse net over them and some fifty petals.
  class Sakura final : public Art {
  public:
    // `still` is day.jpg or night.jpg; its layers are in the folder of that name.
    [[nodiscard]] static std::shared_ptr<Sakura> read(const std::filesystem::path& still, int width, int height);

    enum Layer : std::uint8_t { Sky, Far, Middle, Front, Sun, Glow, LayerCount };
    struct Pixels {
      int width = 0;
      int height = 0;
      // Emptied once they are on the GPU: an art that outlives its context is read again.
      std::vector<std::uint8_t> rgba;
    };
    // How a spot of a layer gives in the wind, in a coarse grid with the top row first.
    struct Give {
      static constexpr int kWidth = 256;
      static constexpr int kHeight = 160;
      std::vector<std::array<float, 4>> cells; // lean x, y; swing x, y
    };

    void to(double seconds) override;

    // A corner of the net over the surface; places run 0 to 1 from the bottom left.
    struct Corner {
      float x = 0.0F;
      float y = 0.0F;
      std::array<float, 4> give{}; // what the wind adds to where the front and the middle are read
      float sun = 1.0F;
      float ray = 0.0F;
    };
    struct Petal {
      float seed = 0.0F;
      float x = 0.0F;
      float y = 0.0F;
      float length = 0.0F; // px
      float blur = 0.0F;   // px
      std::array<float, 3> bend{};
      Mat3 turn;
      std::array<float, 4> give{};
      float opacity = 1.0F;
      bool before = false; // the flowers
    };
    struct Mote {
      float x = 0.0F;
      float y = 0.0F;
      float radius = 0.0F; // px
      std::array<float, 3> color{};
    };
    struct Frame {
      std::array<float, 4> crop{}; // the part of the drawing shown: corner, size
      std::array<float, 2> drift{};
      float flicker = 1.0F;
      std::vector<Corner> net;   // rows of kAcross + 1
      std::vector<Petal> petals; // farthest first; those from `near` on fly before the motes
      std::size_t near = 0;
      std::vector<Mote> motes;
    };
    static constexpr int kAcross = 56;
    static constexpr int kDown = 35;
    // What the surface shows now, `width` x `height` pixels of it.
    void frame(int width, int height, Frame& out) const;

    [[nodiscard]] bool night() const noexcept { return m_night; }
    [[nodiscard]] std::array<Pixels, LayerCount>& layers() const noexcept { return m_layers; }

  private:
    explicit Sakura(bool night);

    struct Loose {
      double x = 0.0;
      double y = 0.0;
      double dx = 0.0;
      double dy = 0.0;
      double age = 0.0;
      std::array<double, 4> look{};
    };

    void shake();
    [[nodiscard]] std::array<float, 4> giveAt(double x, double y) const;
    void addDrifting(int group, int count, int width, int height, const Frame& frame, std::vector<Petal>& out) const;

    bool m_night;
    mutable std::array<Pixels, LayerCount> m_layers;
    std::array<Give, 2> m_give; // front, middle
    Wind m_wind;
    double m_seconds = 0.0;
    std::vector<Loose> m_loose;
    double m_wait = 0.0;
    std::minstd_rand m_random;
  };

} // namespace live
