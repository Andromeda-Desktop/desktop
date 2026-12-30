#pragma once

#include "core/dirty.h"

#include <optional>
#include <string_view>
#include <vector>

struct wlr_box;
struct wlr_output;
struct wlr_output_event_present;
struct wlr_surface;

namespace andromeda {

  class Output;
  class View;

  // What windows and screens ask of and tell the parts drawn over them: banners, screen corners, snap assist, the
  // shell's menus and the on-screen keyboard. Server implements it.
  class OverlayPort {
  public:
    OverlayPort(const OverlayPort&) = delete;
    OverlayPort& operator=(const OverlayPort&) = delete;

    // Hand the pending server-wide set to the flush and clear it.
    [[nodiscard]] virtual Dirty takeDirty() = 0;
    virtual void relayoutBanner() = 0;
    virtual void relayoutQuitConfirm() = 0;
    // Brings the screen corners in line with [screen_corners] and the output layout.
    virtual void syncScreenCorners() = 0;
    // Shows or hides the corners of one output; nothing while they are off.
    virtual void showScreenCorners(const wlr_output* output, bool shown) = 0;
    // The visible overlay that keeps a window from tearing, as IPC names it; empty when none does.
    [[nodiscard]] virtual std::string_view tearingBlocker() const = 0;
    virtual void outputPresented(wlr_output* output, const wlr_output_event_present& event) = 0;
    // The on-screen keyboard's layer surface, or null.
    [[nodiscard]] virtual const wlr_surface* keyboardSurface() const = 0;
    // Where its case rests on `output`, in its coordinates, while windows make room for it. Output asks once its layers
    // are arranged.
    [[nodiscard]] virtual std::optional<wlr_box> settleKeyboard(const Output& output) = 0;

    // Closes the Snap Layouts flyout and ends snap assist: on lock, workspace switch, overview open, output removal.
    virtual void dismissSnapChrome() = 0;
    // The other live members of `view`'s snap group, bottom to top; empty when it is in none.
    [[nodiscard]] virtual std::vector<View*> snapGroupMates(const View* view) = 0;
    virtual void viewUnmapped(const View* view) = 0;
    // A window stopped showing (unmapped, minimized, on a hidden workspace).
    virtual void viewHidden(const View* view) = 0;
    // Asks the shell for the menu of `view` at a layout point.
    virtual void showWindowMenu(const View& view, double lx, double ly) = 0;
    // An output left theme capture: the shell hears of it once no output captures.
    virtual void outputFrozen() = 0;

  protected:
    OverlayPort() = default;
    ~OverlayPort() = default;
  };

} // namespace andromeda
