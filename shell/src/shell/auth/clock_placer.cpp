#include "shell/auth/clock_placer.h"

#include "core/blocking_pool.h"
#include "core/files/wallpaper_library.h"
#include "wallpaper/wallpaper_depth.h"

#include <algorithm>
#include <format>
#include <system_error>
#include <utility>

namespace {
  ClockSpot placeIn(const std::filesystem::path& maskDir, const ClockWant& want, const ClockSearch& search) {
    std::optional<DepthMask> mask;
    if (wallpaper_library::isArt(want.backdrop.wallpaper)) {
      mask = liveDepthMask(want.backdrop.wallpaper, 800);
    } else if (!maskDir.empty() && !want.backdrop.wallpaper.empty()) {
      const auto file = WallpaperDepth::maskFileFor(maskDir, want.backdrop.wallpaper);
      mask = file ? readDepthMask(*file) : std::nullopt;
    }
    return placeClock(mask ? &*mask : nullptr, want, search);
  }

  // The mask that goes with the picture as it is now, and when it was made; empty = no picture to go by.
  std::string maskStamp(const std::filesystem::path& maskDir, const std::string& wallpaper) {
    if (wallpaper_library::isArt(wallpaper)) {
      return "live";
    }
    const auto file = wallpaper.empty() ? std::nullopt : WallpaperDepth::maskFileFor(maskDir, wallpaper);
    if (!file) {
      return {};
    }
    std::error_code ec;
    const auto made = std::filesystem::last_write_time(*file, ec);
    return std::format("{} {}", file->string(), ec ? 0 : made.time_since_epoch().count());
  }
} // namespace

std::vector<ClockPlacer::Known> ClockPlacer::s_known;

std::optional<ClockSpot>
ClockPlacer::spot(Renderer& renderer, ClockState& state, const AuthClockOptions& options, const Want& want) {
  Key key{
      .backdrop = want.backdrop,
      .look = std::format(
          "{} {} {} {} {} {} {} {} {} {}", options.style, state.clockGlass, options.h24, options.seconds, options.stacked,
          want.depth, options.axes.weight,
          options.axes.width, options.axes.round, options.axes.slant
      ),
      .date = state.date,
      .sw = want.sw,
      .sh = want.sh,
      .scale = want.scale,
      .size = want.size,
      .at = want.at,
      .reasonCard = want.reasonCard,
      .luma = !want.luma.empty(),
  };
  if (want.sw > 0.0F && want.sh > 0.0F && (m_key != key || m_stale)) {
    m_stale = false;
    m_key = std::move(key);
    ++m_generation;
    const std::string mask = maskStamp(m_maskDir, want.backdrop.wallpaper);
    const auto at = std::ranges::find_if(s_known, [&](const Known& one) {
      return !one.mask.empty() && one.mask == mask && one.key == *m_key;
    });
    m_looking = at == s_known.end();
    if (!m_looking) {
      m_spot = at->spot;
      m_looks = at->looks;
    }
  }
  // One search at a time: what was asked for while it ran is looked for after it.
  if (m_looking && !m_running) {
    m_running = true;
    Known known{.key = *m_key, .mask = maskStamp(m_maskDir, want.backdrop.wallpaper)};
    ClockSearch found = clockSearch(renderer, state, options, want);
    BlockingPool::instance().run<ClockSpot>(
        want.backdrop.wallpaper, m_alive, [dir = m_maskDir, want, found] { return placeIn(dir, want, found); },
        [this, generation = m_generation, known = std::move(known), looks = found.looks](ClockSpot spot) mutable {
          m_running = false;
          if (generation != m_generation) {
            // Asked again, spot() starts the later one.
            if (m_looking && m_ready) {
              m_ready();
            }
            return;
          }
          m_looking = false;
          m_looks = std::move(looks);
          m_spot = spot;
          if (!known.mask.empty()) {
            std::erase_if(s_known, [&](const Known& one) { return one.key == known.key; });
            if (s_known.size() == kKnown) {
              s_known.erase(s_known.begin());
            }
            known.spot = spot;
            known.looks = m_looks;
            s_known.push_back(std::move(known));
          }
          if (m_ready) {
            m_ready();
          }
        }
    );
  }
  if (m_spot && m_spot->cut > 0 && m_spot->cut < m_looks.size()) {
    state.clockWeight = m_looks[m_spot->cut].weight;
    state.clockVariations = m_looks[m_spot->cut].variations;
  }
  return m_spot;
}
