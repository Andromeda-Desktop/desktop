#pragma once

#include "shell/auth/clock_depth.h"
#include "shell/auth/glass_clock.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

// Sends a clock's glass (GlassClock::clockGlassMask) on its surface's own dsk object when it changes, with what of the
// wallpaper stands in front of it; both apply with the surface's next commit. A new surface (an editor opened again)
// has a new dsk object.
class ClockGlassSync {
public:
  // `front` null: nothing ever stands in front.
  explicit ClockGlassSync(ClockFront* front = nullptr) : m_depth(front) {}

  // What stands in front moves with the picture: gives it for `mask`'s rectangle in the frame being drawn, a byte for
  // each of `across` by `down` points. False while it stands still, as `front` has it.
  using LiveFront =
      std::function<bool(const GlassCoverage& mask, int across, int down, std::vector<std::uint8_t>& out)>;
  void setLive(LiveFront live) { m_live = std::move(live); }

  // The picture drew a new frame: the glass is cut for it with the surface's next commit, which brings that frame.
  void follow(WaylandConnection& connection, WaylandSurface& surface) {
    if (&surface == m_surface && !m_front.empty() && !m_whole) {
      sendFront(connection, surface.dsk(), false);
    }
  }

  // `front` has something new: the next sync() asks it again.
  void depthChanged() { m_depthChanged = true; }

  // What lies over the glass on its surface is another: the next sync() sends the front with it. `moving`: it keeps
  // changing, so the front has fewer points (moving_glass) until a call that says otherwise.
  void coverChanged(bool moving) {
    m_coverChanged = true;
    m_coverMoves = moving;
  }

  // What stands in front of the glass is still being cut: the clock shows whole for now.
  [[nodiscard]] bool waiting() const noexcept { return m_waiting; }

  // While the picture behind is drawn blurred the clock is whole: the front leaves the glass and is kept here for its
  // return. Applies with the surface's next commit.
  void setWhole(WaylandConnection& connection, WaylandSurface& surface, bool whole) {
    if (std::exchange(m_whole, whole) != whole && &surface == m_surface) {
      sendFront(connection, surface.dsk(), false);
    }
  }

  // The clock is not seen and keeps no glass buffers: the next sync() sends them again, and the ink stays, since the
  // compositor tells it only when it changes.
  void drop(WaylandConnection& connection, WaylandSurface& surface) {
    if (DskSurfaceClient* dsk = surface.dsk(); dsk != nullptr) {
      dsk->setGlassMask(connection.shm(), {});
    }
    forget();
  }

  // The clock's glass fades with its glance layer: call when that changes; applies with the surface's next commit.
  void fade(WaylandSurface& surface, const GlassClock& clock) {
    if (&surface != m_surface) {
      return;
    }
    const float opacity = clock.clockGlassOpacity();
    DskSurfaceClient* dsk = surface.dsk();
    if (opacity != m_opacity && dsk != nullptr && dsk->setGlassMaskOpacity(opacity)) {
      m_opacity = opacity;
    }
  }

  // How frosted the clock's glass is; applies with the surface's next commit.
  void frost(WaylandSurface& surface, const GlassClock& clock) {
    const float frost = clock.clockGlassFrost();
    DskSurfaceClient* dsk = surface.dsk();
    if (frost != m_frost && dsk != nullptr && dsk->setGlassMaskFrost(frost)) {
      m_frost = frost;
    }
  }

  // After the clock's layout.
  void sync(
      WaylandConnection& connection, WaylandSurface& surface, Renderer& renderer, GlassClock& clock,
      const ClockBackdrop& backdrop = {}
  ) {
    if (&surface != m_surface) {
      m_surface = &surface;
      forget();
      m_opacity = 1.0F;
      m_frost = 0.0F;
      clock.setClockGlassInk(glass::Ink::White, false);
    }
    fade(surface, clock);
    frost(surface, clock);
    GlassCoverage mask = clock.clockGlassMask(renderer);
    const bool maskChanged = mask != m_sent;
    DskSurfaceClient* dsk = surface.dsk();
    // Only shaped glass has a front.
    const ClockBackdrop over = m_depth != nullptr && dsk != nullptr && dsk->shapesGlass() ? backdrop : ClockBackdrop{};
    const bool coverChanged = std::exchange(m_coverChanged, false);
    if (!maskChanged && over == m_backdrop && !m_depthChanged) {
      if (coverChanged) {
        sendFront(connection, dsk, false);
      }
      clock.setClockGlassDrawn(m_drawn);
      return;
    }
    std::optional<std::vector<std::uint8_t>> front = std::vector<std::uint8_t>{};
    if (m_depth != nullptr) {
      front = m_depth->front(over, mask);
    }
    m_waiting = !front;
    // The shown front fits the glass shown now: both stay until the cut for the new box is there.
    if (!front && !m_front.empty() && over == m_frontBackdrop) {
      m_waiting = false;
      m_coverChanged = coverChanged;
      clock.setClockGlassDrawn(m_drawn);
      return;
    }
    m_depthChanged = false;
    m_backdrop = over;
    const bool moved = mask.x != m_sent.x
        || mask.y != m_sent.y
        || mask.width != m_sent.width
        || mask.height != m_sent.height;
    if (maskChanged) {
      if (dsk != nullptr) {
        dsk->setOnGlassMaskInk([&clock](glass::Ink ink, bool animate) { clock.setClockGlassInk(ink, animate); });
      }
      const bool sent = dsk != nullptr && dsk->setGlassMask(connection.shm(), clock.clockGlassShape(mask));
      m_drawn = sent && dsk->shapesGlass() && !mask.alpha.empty();
      m_sent = std::move(mask);
      // The compositor drops the front with the mask.
      if (m_sent.alpha.empty()) {
        m_front.clear();
        m_onGlass.clear();
      }
    }
    m_front = std::move(front).value_or(std::vector<std::uint8_t>{});
    m_frontBackdrop = over;
    sendFront(connection, dsk, moved);
    clock.setClockGlassDrawn(m_drawn);
  }

private:
  void forget() {
    m_sent = {};
    m_front.clear();
    m_onGlass.clear();
    m_frontBackdrop = {};
    m_backdrop = {};
    m_drawn = false;
  }

  // Sends what the glass should have in front now; `moved`: the mask's rectangle changed, so send it again.
  void sendFront(WaylandConnection& connection, DskSurfaceClient* dsk, bool moved) {
    static const std::vector<std::uint8_t> kNone;
    // What moves is cut again for every frame: a large clock takes it at fewer pixels than its own.
    constexpr int kLiveMost = 110'000;
    int across = m_sent.pixelWidth;
    int down = m_sent.pixelHeight;
    const std::vector<std::uint8_t>* wanted = m_whole ? &kNone : &m_front;
    if (!wanted->empty() && m_live) {
      int step = 1;
      while (across / step * (down / step) > kLiveMost) {
        ++step;
      }
      const int liveAcross = std::max(across / step, 1);
      const int liveDown = std::max(down / step, 1);
      if (m_live(m_sent, liveAcross, liveDown, m_moving)) {
        wanted = &m_moving;
        across = liveAcross;
        down = liveDown;
      }
    }
    GlassCoverage fewer;
    if (m_coverMoves && wanted != &m_moving && m_depth != nullptr && across * down > moving_glass::kMostPixels) {
      fewer.alpha = *wanted;
      fewer.pixelWidth = across;
      fewer.pixelHeight = down;
      fewer.alpha.resize(static_cast<std::size_t>(across) * static_cast<std::size_t>(down), 0);
      fewer = coarser(fewer, moving_glass::kMostPixels);
      if (wanted->empty()) {
        fewer.alpha.clear();
      }
      wanted = &fewer.alpha;
      across = fewer.pixelWidth;
      down = fewer.pixelHeight;
    }
    if (m_depth != nullptr && !m_sent.alpha.empty() && m_depth->cover(m_sent, across, down, *wanted, m_covered)) {
      wanted = &m_covered;
    }
    if ((*wanted != m_onGlass || (moved && !wanted->empty()))
        && dsk != nullptr
        && dsk->setGlassMaskFront(
            connection.shm(), *wanted, across, down,
            m_sent.width > 0 ? static_cast<float>(across) / static_cast<float>(m_sent.width) : 1.0F
        )) {
      m_onGlass = *wanted;
    }
  }

  ClockFront* m_depth = nullptr;
  WaylandSurface* m_surface = nullptr;
  GlassCoverage m_sent;
  // The cut for m_sent, and what the compositor holds of it: nothing while the clock is whole.
  std::vector<std::uint8_t> m_front;
  std::vector<std::uint8_t> m_onGlass;
  LiveFront m_live;
  std::vector<std::uint8_t> m_moving;
  bool m_whole = false;
  // What m_front was cut from, and what the last sync stood over.
  ClockBackdrop m_frontBackdrop;
  ClockBackdrop m_backdrop;
  bool m_depthChanged = false;
  bool m_coverChanged = false;
  bool m_coverMoves = false;
  std::vector<std::uint8_t> m_covered;
  bool m_waiting = false;
  bool m_drawn = false;
  float m_opacity = 1.0F;
  float m_frost = 0.0F;
};
