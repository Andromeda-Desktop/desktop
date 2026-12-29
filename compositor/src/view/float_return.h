#pragma once

#include <optional>
#include <utility>
#include <variant>

extern "C" {
#include <wlr/util/box.h>
}

namespace andromeda {

  // A float that opened maximized has no box from before: it returns to the size its client picks, placed as a new
  // float.
  struct ClientSizedRestore {};
  // What a float returns to when it leaves maximize or a snap.
  using FloatRestore = std::variant<wlr_box, ClientSizedRestore>;

  // Where a float goes back to from maximize, fullscreen and a snap, and the boxes the first and last put it in.
  class FloatReturn {
  public:
    void setMaximize(std::optional<FloatRestore> restore) { m_maximize = restore; }
    [[nodiscard]] const std::optional<FloatRestore>& maximize() const { return m_maximize; }
    [[nodiscard]] std::optional<FloatRestore> takeMaximize() { return std::exchange(m_maximize, std::nullopt); }
    [[nodiscard]] const wlr_box* maximizeBox() const { return boxOf(m_maximize); }

    void setFullscreen(std::optional<wlr_box> box) { m_fullscreen = box; }
    [[nodiscard]] const std::optional<wlr_box>& fullscreen() const { return m_fullscreen; }
    [[nodiscard]] std::optional<wlr_box> takeFullscreen() { return std::exchange(m_fullscreen, std::nullopt); }

    // Maximize changes under fullscreen: only the box fullscreen returns to moves on.
    void maximizeUnderFullscreen(const wlr_box& maximizedBox);
    void unmaximizeUnderFullscreen();

    void setSnap(std::optional<FloatRestore> restore) { m_snap = restore; }
    [[nodiscard]] const std::optional<FloatRestore>& snap() const { return m_snap; }
    void clearSnap();

    // The box the float was last put in, so a refit acts only when its settings moved it.
    void placeMaximized(const wlr_box& box) { m_maximizedBox = box; }
    [[nodiscard]] bool maximizedAt(const wlr_box& box) const { return same(m_maximizedBox, box); }
    void placeSnapped(const wlr_box& box) { m_snappedBox = box; }
    [[nodiscard]] bool snappedAt(const wlr_box& box) const { return same(m_snappedBox, box); }

    // Keeps each box at the same fraction of the area when the output changes. Snaps follow their spot instead.
    void remap(const wlr_box& previousArea, const wlr_box& targetArea);

  private:
    [[nodiscard]] static const wlr_box* boxOf(const std::optional<FloatRestore>& restore) {
      return restore ? std::get_if<wlr_box>(&*restore) : nullptr;
    }
    [[nodiscard]] static bool same(const wlr_box& a, const wlr_box& b) {
      return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
    }

    std::optional<FloatRestore> m_maximize;
    std::optional<wlr_box> m_fullscreen;
    std::optional<FloatRestore> m_snap;
    wlr_box m_maximizedBox{};
    wlr_box m_snappedBox{};
  };

} // namespace andromeda
