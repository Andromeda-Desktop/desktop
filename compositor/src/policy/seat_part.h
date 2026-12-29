#pragma once

#include <cstdint>

struct wlr_keyboard;
struct wlr_seat;

namespace andromeda {

  class ToplevelDragManager;

  // What the parts below Seat ask of it.
  class SeatPart {
  public:
    SeatPart(const SeatPart&) = delete;
    SeatPart& operator=(const SeatPart&) = delete;

    [[nodiscard]] virtual wlr_seat* wlr() const = 0;
    [[nodiscard]] virtual ToplevelDragManager& toplevelDrags() const = 0;
    // The keyboard clients get their keymap from; null when no device has one yet.
    [[nodiscard]] virtual wlr_keyboard* keyboard() const = 0;
    // Null when the last keyboard left: clients then keep a keymap of the configured layout.
    virtual void setKeyboard(wlr_keyboard* keyboard) = 0;
    // The configured layout, for clients that bind the keyboard while no device is there.
    virtual void applyKeymap() = 0;
    virtual void updateShelfDrag() = 0;

    virtual void notifyPointerModifiers(bool clear = false) = 0;

  protected:
    SeatPart() = default;
    ~SeatPart() = default;
  };

} // namespace andromeda
