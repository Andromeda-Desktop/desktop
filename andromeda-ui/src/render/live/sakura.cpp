#include "render/live/sakura.h"

#include "core/log.h"
#include "render/core/image_file_loader.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stb/stb_image_resize2.h>
#include <string>
#include <utility>

namespace live {

  namespace {

    constexpr Logger kLog("live-sakura");

    // The first frame is this far into its time: a calm just before a gust.
    constexpr double kStart = 184.0;
    constexpr float kDrawing = 1.6F;  // its width to its height
    constexpr double kMargin = 0.965; // the part of the layers shown, so that what sways never shows their edge
    constexpr double kGiveMost = 1.6; // what a full channel of wind-*.png stands for
    constexpr std::size_t kLooseMost = 14;

    // The blossoms petals come loose from, from the bottom left of the drawing.
    constexpr auto kBlossoms = std::to_array<std::array<float, 2>>(
        {{0.836F, 0.856F}, {0.896F, 0.832F}, {0.734F, 0.748F}, {0.806F, 0.748F}, {0.786F, 0.783F}, {0.675F, 0.645F},
         {0.635F, 0.683F}, {0.646F, 0.642F}, {0.604F, 0.678F}, {0.650F, 0.689F}, {0.568F, 0.725F}, {0.557F, 0.598F},
         {0.634F, 0.698F}, {0.502F, 0.549F}, {0.538F, 0.712F}, {0.503F, 0.591F}, {0.450F, 0.622F}, {0.479F, 0.678F},
         {0.462F, 0.610F}, {0.828F, 0.644F}, {0.738F, 0.648F}, {0.827F, 0.544F}, {0.856F, 0.570F}, {0.850F, 0.593F},
         {0.820F, 0.418F}, {0.818F, 0.445F}, {0.832F, 0.524F}, {0.698F, 0.298F}, {0.787F, 0.295F}, {0.819F, 0.344F},
         {0.696F, 0.215F}, {0.719F, 0.361F}, {0.906F, 0.538F}, {0.952F, 0.605F}, {0.908F, 0.576F}, {0.946F, 0.571F},
         {0.967F, 0.524F}, {0.623F, 0.809F}, {0.608F, 0.807F}, {0.598F, 0.905F}, {0.481F, 0.966F}, {0.549F, 0.892F},
         {0.516F, 0.851F}, {0.642F, 0.537F}, {0.616F, 0.521F}, {0.582F, 0.507F}, {0.608F, 0.442F}, {0.904F, 0.396F},
         {0.829F, 0.241F}, {0.871F, 0.285F}, {0.871F, 0.219F}, {0.842F, 0.213F}, {0.934F, 0.111F}, {0.929F, 0.160F},
         {0.966F, 0.134F}}
    );

    double fraction(double x) { return x - std::floor(x); }
    double smooth(double from, double to, double x) {
      const double t = std::clamp((x - from) / (to - from), 0.0, 1.0);
      return t * t * (3.0 - 2.0 * t);
    }
    double inLayers(double at, double from, double size) { return (from + at * size - 0.5) * kMargin + 0.5; }

    Mat3 turned(const std::array<double, 3>& axis, double angle) {
      const double length = std::max(std::hypot(axis[0], axis[1], axis[2]), 1e-6);
      const double x = axis[0] / length;
      const double y = axis[1] / length;
      const double z = axis[2] / length;
      const double c = std::cos(angle);
      const double s = std::sin(angle);
      const double k = 1.0 - c;
      Mat3 m;
      m.m = {static_cast<float>(k * x * x + c),     static_cast<float>(k * x * y + s * z),
             static_cast<float>(k * x * z - s * y), static_cast<float>(k * x * y - s * z),
             static_cast<float>(k * y * y + c),     static_cast<float>(k * y * z + s * x),
             static_cast<float>(k * x * z + s * y), static_cast<float>(k * y * z - s * x),
             static_cast<float>(k * z * z + c)};
      return m;
    }

    // Never larger than the surface needs.
    bool readLayer(const std::filesystem::path& file, double share, int needed, Sakura::Pixels& out) {
      auto image = loadImageFile(file.string());
      if (!image.has_value()) {
        kLog.warn("{}: {}", file.string(), image.error());
        return false;
      }
      const int width = std::max(static_cast<int>(std::lround(needed * share)), 1);
      if (width < image->width) {
        const int height =
            std::max(static_cast<int>(std::lround(static_cast<double>(image->height) * width / image->width)), 1);
        std::vector<std::uint8_t> resized(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
        if (stbir_resize_uint8_linear(
                image->rgba.data(), image->width, image->height, 0, resized.data(), width, height, 0, STBIR_RGBA_PM
            )
            == nullptr) {
          return false;
        }
        image->rgba = std::move(resized);
        image->width = width;
        image->height = height;
      }
      out = {.width = image->width, .height = image->height, .rgba = std::move(image->rgba)};
      return true;
    }

    bool readGive(const std::filesystem::path& file, Sakura::Give& out) {
      const auto image = loadImageFile(file.string());
      if (!image.has_value() || image->width != Sakura::Give::kWidth || image->height != Sakura::Give::kHeight) {
        kLog.warn("{}: {}", file.string(), image.has_value() ? "not the size it should be" : image.error());
        return false;
      }
      out.cells.resize(image->rgba.size() / 4);
      for (std::size_t i = 0; i < image->rgba.size(); ++i) {
        out.cells[i / 4][i % 4] = static_cast<float>((image->rgba[i] / 255.0 * 2.0 - 1.0) * kGiveMost);
      }
      return true;
    }

    // A sine to a thousandth: the net asks for thousands a frame.
    double wave(double x) noexcept {
      double turns = x * (0.5 * std::numbers::inv_pi);
      turns -= std::floor(turns + 0.5);
      const double y = turns * (8.0 - 16.0 * std::abs(turns));
      return y * (0.775 + 0.225 * std::abs(y));
    }

    std::array<double, 4> look(const Sakura::Give& give, double x, double y) {
      const double u = std::clamp(x * Sakura::Give::kWidth - 0.5, 0.0, Sakura::Give::kWidth - 1.001);
      const double v = std::clamp((1.0 - y) * Sakura::Give::kHeight - 0.5, 0.0, Sakura::Give::kHeight - 1.001);
      const auto i = static_cast<std::size_t>(u);
      const auto j = static_cast<std::size_t>(v);
      const double f = u - static_cast<double>(i);
      const double g = v - static_cast<double>(j);
      const auto* row = &give.cells[j * Sakura::Give::kWidth + i];
      const auto* next = row + Sakura::Give::kWidth;
      std::array<double, 4> out{};
      for (std::size_t c = 0; c < 4; ++c) {
        out[c] = (row[0][c] * (1.0 - f) + row[1][c] * f) * (1.0 - g) + (next[0][c] * (1.0 - f) + next[1][c] * f) * g;
      }
      return out;
    }

  } // namespace

  Sakura::Sakura(bool night) : Art(Kind::Sakura), m_night(night), m_wind(kStart), m_random(3) {}

  std::shared_ptr<Sakura> Sakura::read(const std::filesystem::path& still, int width, int height) {
    const std::string name = still.stem().string();
    if ((name != "day" && name != "night") || width <= 0 || height <= 0) {
      return nullptr;
    }
    std::shared_ptr<Sakura> art(new Sakura(name == "night"));
    const std::filesystem::path folder = still.parent_path();
    const int needed = static_cast<int>(
        std::ceil(std::max(static_cast<double>(width), static_cast<double>(height) * kDrawing) / kMargin)
    );
    struct File {
      Layer layer;
      const char* name;
      double share; // of the size of the front that it is worth
    };
    constexpr auto kFiles = std::to_array<File>(
        {{Sky, "sky", 1.0},
         {Far, "far", 0.5},
         {Middle, "middle", 0.75},
         {Front, "front", 1.0},
         {Sun, "sun", 0.5},
         {Glow, "glow", 1.0}}
    );
    for (const File& file : kFiles) {
      if (!readLayer(
              folder / name / (std::string(file.name) + ".webp"), file.share, needed, art->m_layers[file.layer]
          )) {
        return nullptr;
      }
    }
    if (!readGive(folder / "wind-front.png", art->m_give[0]) || !readGive(folder / "wind-middle.png", art->m_give[1])) {
      return nullptr;
    }
    return art;
  }

  void Sakura::to(double seconds) {
    m_seconds = std::max(m_seconds, seconds);
    while (m_wind.seconds() < kStart + m_seconds) {
      m_wind.step();
      shake();
    }
  }

  // A puff that comes up shakes petals loose; they come off slowly and then ride with it.
  void Sakura::shake() {
    constexpr double kStep = Wind::kStep;
    const double blows = std::max(m_wind.blows(), 0.0);
    std::uniform_real_distribution<double> any;
    m_wait -= kStep;
    if (m_wind.blows() > 0.18 && m_wind.rises() > 0.05 && m_wait <= 0.0 && m_loose.size() < kLooseMost) {
      const auto& from = kBlossoms[std::uniform_int_distribution<std::size_t>(0, kBlossoms.size() - 1)(m_random)];
      m_wait = 0.12 + 0.38 * any(m_random);
      m_loose.push_back(
          {.x = from[0] + 0.03 * (any(m_random) - 0.5),
           .y = from[1] + 0.03 * (any(m_random) - 0.5),
           .look = {any(m_random), any(m_random), any(m_random), any(m_random)}}
      );
    }
    for (Loose& petal : m_loose) {
      petal.age += kStep;
      const double off = std::min(petal.age / 1.2, 1.0);
      petal.dx += (-(0.10 + 0.11 * blows + 0.05 * petal.look[0]) * off - petal.dx) * 2.0 * kStep;
      petal.dy +=
          (-(0.045 + 0.05 * petal.look[1]) * off + 0.030 * std::sin(petal.age * 2.1 + petal.look[2] * 6.0) - petal.dy)
          * 2.2
          * kStep;
      petal.x += petal.dx * kStep;
      petal.y += petal.dy * kStep;
    }
    std::erase_if(m_loose, [](const Loose& petal) { return petal.x < -0.1 || petal.y < -0.1; });
  }

  // What to add to where the front and the middle are read at x, y of the layers, so that they seem moved.
  std::array<float, 4> Sakura::giveAt(double x, double y) const {
    const double t = kStart + m_seconds;
    const double ago = m_wind.seconds() - t;
    // The picture ends at its edge: what is near it gives less.
    const double edge = std::clamp((std::min({x, 1.0 - x, y, 1.0 - y}) + 0.017) * 0.8, 0.0, 1.0);
    std::array<float, 4> out{};
    for (std::size_t k = 0; k < 2; ++k) {
      const auto layer = static_cast<double>(k);
      const std::array<double, 4> wood = look(m_give[k], x, y);
      if (std::ranges::all_of(wood, [](double way) { return std::abs(way) < 1e-3; })) {
        continue; // open sky
      }
      const Wind::Bend bend = m_wind.bend((1.0 - x) * 1.5 + 0.25 * layer + ago);
      const double beat = x * 7.0 + y * 5.0 + layer * 2.0;
      const double breath =
          wave(t * 0.83 - x * 2.6 + y * 1.7 + layer) + 0.45 * wave(t * 1.37 - x * 3.9 + y * 2.3 + 1.0 + layer);
      const double reach = k == 0 ? 0.020 : 0.016;
      const double lean = bend.bough * reach + bend.twig * reach * 0.22 * wave(beat);
      const double swing = 0.0022 * breath
          + bend.bough * reach * 0.80
          + bend.twig * reach * 0.26 * wave(beat * 1.7 + std::numbers::pi / 2.0);
      const double flutter = 0.0042
          * (0.35 + std::clamp(bend.bough + 0.4, 0.0, 1.6))
          * std::min(std::sqrt(wood[2] * wood[2] + wood[3] * wood[3]), 1.0);
      const double dx = wood[0] * lean + wood[2] * swing + flutter * (noise(x * 9.0 + t * 0.61, y * 6.0 + 3.0) - 0.5);
      const double dy =
          wood[1] * lean + wood[3] * swing + flutter * (noise(x * 9.0 + t * 0.11 + 9.0, y * 6.0 + t * 0.57) - 0.5);
      const double length = std::sqrt(dx * dx + dy * dy);
      // Far from the edge that changes nothing.
      const double held = length < edge * 0.02 ? 1.0
          : length > 1e-9 && edge > 1e-6       ? edge * std::tanh(length / edge) / length
                                               : 0.0;
      out[k * 2] = static_cast<float>(-dx * held);
      out[k * 2 + 1] = static_cast<float>(-dy * held);
    }
    return out;
  }

  void
  Sakura::addDrifting(int group, int count, int width, int height, const Frame& frame, std::vector<Petal>& out) const {
    const double t = kStart + m_seconds;
    const Wind::Ride ride = m_wind.ride(m_wind.seconds() - t);
    const double unit = 0.044 * std::min(static_cast<double>(width), height * static_cast<double>(kDrawing));
    for (int i = 0; i < count; ++i) {
      const double id = i + group * 100.0;
      const double a = chance(id);
      const double b = chance(id + 17.3);
      const double c = chance(id + 31.7);
      // Its size and speed go with how near it is.
      const double near = group == 0 ? std::lerp(0.24, 0.50, a)
          : group == 1               ? std::lerp(0.60, 1.10, a * a)
                                     : std::lerp(1.7, 2.1, a);
      const double blur = group == 0 ? std::lerp(1.1, 0.7, a)
          : group == 1               ? std::abs(near - 0.9) * 1.6
                                     : std::lerp(4.0, 6.0, a);
      const double falls = b + ride.fallen * (0.042 + 0.024 * b) * std::pow(near, 0.75);
      const double round = std::floor(falls);
      const double way = falls - round;
      const double from = chance(id * 1.7 + round * 7.13);
      const double v = chance(id * 3.1 + round * 2.7);
      const double beat = v * 40.0;
      const double rocks = ride.turned * (0.9 + 0.5 * c) + beat;
      const double sway = std::sin(rocks);
      const double blown = ride.carried
          + 0.07 * std::sin(t * 0.093 + 1.0)
          + 0.045 * std::sin(t * 0.151)
          + 0.016 * std::sin(t * 0.47 + a * 2.0);
      const double x =
          fraction((from * 1.6 - blown * std::pow(near, 0.6) - way * (0.35 + 0.25 * v) + 0.022 * near * sway) / 1.6)
              * 1.6
          - 0.3;
      const double y = 1.2 - 1.4 * way + 0.012 * near * std::cos(2.0 * rocks);
      const double length = unit * near * (0.85 + 0.3 * v);
      const double reach = length / std::min(width, height);
      if (x < -reach || x > 1.0 + reach || y < -reach || y > 1.0 + reach) {
        continue;
      }
      const std::array<double, 3> axis = {
          chance(id + round * 5.0) - 0.5, chance(id + round * 9.0) - 0.5, 0.55 * (chance(id + round * 3.0) - 0.5)
      };
      const double hollow = std::lerp(0.2, 0.42, a);
      out.push_back(
          {.seed = static_cast<float>(id),
           .x = static_cast<float>(x),
           .y = static_cast<float>(y),
           .length = static_cast<float>(length),
           .blur = static_cast<float>(blur * height / 1200.0),
           .bend =
               {static_cast<float>(hollow), static_cast<float>(std::lerp(0.10, 0.30, c)),
                static_cast<float>(hollow * 30.0)},
           .turn = turned({0.25, 0.1, 1.0}, v * 6.28 + 0.25 * sway)
               * turned(axis, ride.turned * (0.55 + 0.75 * c) * (b > 0.5 ? 1.0 : -1.0) + beat + 0.55 * sway),
           .give = giveAt(inLayers(x, frame.crop[0], frame.crop[2]), inLayers(y, frame.crop[1], frame.crop[3])),
           .before = group > 0}
      );
    }
  }

  void Sakura::frame(int width, int height, Frame& out) const {
    const double t = kStart + m_seconds;
    const double ago = m_wind.seconds() - t;
    // The middle of the drawing, as the still under it is cropped.
    const float shape = static_cast<float>(width) / static_cast<float>(std::max(height, 1));
    const float across = std::min(shape / kDrawing, 1.0F);
    const float down = std::min(kDrawing / shape, 1.0F);
    out.crop = {(1.0F - across) / 2.0F, (1.0F - down) / 2.0F, across, down};
    out.drift = {
        static_cast<float>((std::sin(t * 0.093) + 0.5 * std::sin(t * 0.151 + 1.0)) * 0.0045),
        static_cast<float>(0.6 * std::sin(t * 0.117 + 2.0) * 0.0045)
    };
    out.flicker = m_night ? static_cast<float>(1.0 + 0.05 * std::sin(t * 1.7) * std::sin(t * 0.63 + 2.0)) : 1.0F;

    // Where each corner lies from the sun: at which angle, and how much of the light comes that far.
    static const auto kRays = [] {
      std::vector<std::array<double, 2>> rays;
      for (int row = 0; row <= kDown; ++row) {
        for (int column = 0; column <= kAcross; ++column) {
          const double right = (static_cast<double>(column) / kAcross - 0.12) * 1.6;
          const double up = static_cast<double>(row) / kDown - 1.12;
          rays.push_back({std::atan2(right, -up), std::exp(-std::hypot(right, up) * 1.1)});
        }
      }
      return rays;
    }();
    out.net.clear();
    const double carried = m_wind.ride(ago).carried;
    for (int row = 0; row <= kDown; ++row) {
      for (int column = 0; column <= kAcross; ++column) {
        const double x = static_cast<double>(column) / kAcross;
        const double y = static_cast<double>(row) / kDown;
        Corner corner{.x = static_cast<float>(x), .y = static_cast<float>(y)};
        corner.give = giveAt(inLayers(x, out.crop[0], out.crop[2]), inLayers(y, out.crop[1], out.crop[3]));
        // The sun comes through leaves that move above.
        const double u = out.crop[0] + x * out.crop[2];
        const double v = out.crop[1] + y * out.crop[3];
        const double leaves = smooth(
            0.25, 0.75,
            noise(u * 3.2 + t * 0.045 + carried * 0.6, v * 2.4 - t * 0.03) * 0.7
                + noise(u * 7.0 - t * 0.08 + 7.0 + carried, v * 5.0 + t * 0.05 + 7.0) * 0.3
        );
        corner.sun = static_cast<float>(m_night ? std::lerp(0.86, 1.12, leaves) : std::lerp(0.62, 1.28, leaves));
        if (!m_night) {
          const auto& [angle, reach] = kRays[out.net.size()];
          corner.ray = static_cast<float>(
              smooth(
                  0.45, 0.95, noise(angle * 9.0 + t * 0.05, 1.0) * 0.6 + noise(angle * 23.0 - t * 0.07 + 9.0, 2.0) * 0.4
              )
              * reach
          );
        }
        out.net.push_back(corner);
      }
    }

    out.petals.clear();
    addDrifting(0, 40, width, height, out, out.petals);
    addDrifting(1, 17, width, height, out, out.petals);
    const double unit = 0.044 * std::min(static_cast<double>(width), height * static_cast<double>(kDrawing));
    for (const Loose& loose : m_loose) {
      const auto& [a, b, c, d] = loose.look;
      // Where its blossom stands on the surface; from there on it flies.
      const double x = (loose.x - loose.dx * ago - 0.5) / kMargin + 0.5;
      const double y = (loose.y - loose.dy * ago - 0.5) / kMargin + 0.5;
      const double u = (x - out.crop[0]) / out.crop[2];
      const double v = (y - out.crop[1]) / out.crop[3];
      const double hollow = std::lerp(0.2, 0.42, b);
      out.petals.push_back(
          {.seed = static_cast<float>(300.0 + a * 50.0),
           .x = static_cast<float>(u),
           .y = static_cast<float>(v),
           .length = static_cast<float>(
               unit * std::lerp(0.62, 0.95, d) * std::lerp(0.7, 1.0, std::min(loose.age / 0.5, 1.0))
           ),
           .blur = static_cast<float>(0.5 * height / 1200.0),
           .bend =
               {static_cast<float>(hollow), static_cast<float>(std::lerp(0.10, 0.30, c)),
                static_cast<float>(hollow * 30.0)},
           .turn = turned({0.25, 0.1, 1.0}, b * 6.28)
               * turned(
                       {c - 0.5, d - 0.5, 0.3 * (a - 0.5)},
                       (loose.age - ago) * (1.1 + 0.8 * a) * (b > 0.5 ? 1.0 : -1.0) + a * 6.0
               ),
           .give = giveAt(inLayers(u, out.crop[0], out.crop[2]), inLayers(v, out.crop[1], out.crop[3])),
           .opacity = static_cast<float>(std::min(loose.age / 0.35, 1.0)),
           .before = true}
      );
    }
    out.near = out.petals.size();
    addDrifting(2, 2, width, height, out, out.petals);

    out.motes.clear();
    for (int i = 0; i < (m_night ? 34 : 26); ++i) {
      const double a = chance(i + 0.3);
      const double b = chance(i + 5.1);
      const double d = chance(i + 9.7);
      const double glows = smooth(0.35, 1.0, noise(t * (0.16 + 0.2 * a) + b * 90.0)) * std::lerp(1.0, 0.45, d);
      if (glows <= 0.004) {
        continue;
      }
      const double size = (m_night ? std::lerp(2.2, 8.0, d * d * d) : std::lerp(2.0, 9.0, d * d * d)) * width / 1920.0;
      const double light = std::pow(glows, 0.6) * (m_night ? 1.0 : 0.45);
      const std::array<double, 3> color = m_night ? std::array{1.0, 0.80, 0.48} : std::array{0.75, 0.70, 0.58};
      out.motes.push_back(
          {.x = static_cast<float>(
               fraction(a + t * 0.004 * (b - 0.3) + 0.03 * std::sin(t * 0.13 + a * 30.0)) * 1.1 - 0.05
           ),
           .y = static_cast<float>(
               fraction(b + t * 0.006 * (a - 0.35) + 0.04 * std::sin(t * 0.17 + b * 30.0)) * 1.1 - 0.05
           ),
           .radius = static_cast<float>(1.4 * 2.6 * size),
           .color = {
               static_cast<float>(color[0] * light), static_cast<float>(color[1] * light),
               static_cast<float>(color[2] * light)
           }}
      );
    }
  }

} // namespace live
