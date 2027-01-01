#include "render/live/turning_galaxy.h"

#include "core/log.h"
#include "render/live/wind.h"
#include "util/file_utils.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace live {

  namespace {
    constexpr Logger kLog("live-galaxy");
    constexpr double kStart = 30.0; // the first frame is this far into its time
    constexpr double kDrawing = 3840.0;
    constexpr double kMeteorEvery = 48.0; // s
  } // namespace

  TurningGalaxy::TurningGalaxy() : Art(Kind::Galaxy), m_seconds(kStart) {}

  std::shared_ptr<TurningGalaxy> TurningGalaxy::read(const std::filesystem::path& still, int width, int height) {
    if (width <= 0 || height <= 0) {
      return nullptr;
    }
    std::shared_ptr<TurningGalaxy> art(new TurningGalaxy);
    const std::filesystem::path folder = still.parent_path();
    // The disc from above is a sixth wider than the drawing, and leans away.
    const int across = static_cast<int>(std::ceil(std::max<double>(width, height * 16.0 / 9.0)));
    if (!readPixels(folder / "base.webp", across, art->m_layers[Base])
        || !readPixels(folder / "light.webp", across, art->m_layers[Light])
        || !readPixels(folder / "turn.webp", std::max(across * 11 / 10, 1024), art->m_layers[Turn])) {
      return nullptr;
    }
    const auto bytes = FileUtils::readBinaryFile((folder / "stars.bin").string());
    if (bytes.empty() || bytes.size() % sizeof(Star) != 0) {
      kLog.warn("{}: no stars", (folder / "stars.bin").string());
      return nullptr;
    }
    art->m_stars.resize(bytes.size() / sizeof(Star));
    std::memcpy(art->m_stars.data(), bytes.data(), bytes.size());
    return art;
  }

  void TurningGalaxy::to(double seconds) { m_seconds = std::fmod(kStart + seconds, kRound); }

  std::optional<TurningGalaxy::Meteor> TurningGalaxy::meteor() const {
    const double turn = std::floor(m_seconds / kMeteorEvery);
    const auto any = [turn](double k) { return chance(turn * 5.0 + k); };
    const double flies = (m_seconds - turn * kMeteorEvery - 8.0 - 32.0 * any(1.0)) / 0.75;
    if (flies <= 0.0 || flies >= 1.25) {
      return std::nullopt;
    }
    const double x = std::lerp(0.08, 0.78, any(2.0)) * kDrawing;
    const double y = std::lerp(0.33, 0.46, any(3.0)) * kDrawing;
    const double dx = std::lerp(700.0, 1000.0, any(4.0));
    const double dy = dx * std::lerp(0.15, 0.45, any(5.0));
    const double head = std::min(flies, 1.0);
    const double tail = std::max(head - 0.42, 0.0);
    return Meteor{
        .path =
            {static_cast<float>(x + dx * tail), static_cast<float>(y + dy * tail), static_cast<float>(x + dx * head),
             static_cast<float>(y + dy * head)},
        .light = static_cast<float>(0.9 * std::pow(std::sin(std::numbers::pi * std::min(flies / 1.25, 1.0)), 0.7)),
    };
  }

} // namespace live
