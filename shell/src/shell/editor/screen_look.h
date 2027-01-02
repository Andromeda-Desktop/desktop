#pragma once

#include "shell/editor/clock_samples.h"
#include "shell/editor/editor_chrome.h"
#include "shell/editor/picture_colours.h"
#include "widgets/placed_widgets.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct LockscreenConfig;

// A look: a whole screen that one tap puts on.
namespace editor {

  struct ScreenLook {
    // Clock: one kept before looks held the screen, which dresses the clock and leaves the rest.
    enum class Holds : std::uint8_t { Clock, Screen };

    Holds holds = Holds::Screen;
    // The side it was made on. The desktop's clock is one of `widgets`; the lock screen's is the members under `clock`.
    Side side = Side::LockScreen;
    // None: the picture in use stays. Empty, on the lock screen: the desktop's.
    std::optional<std::string> picture;
    ClockLook clock;
    // As lockscreen.clock_place, and so on.
    std::string place;
    std::string layout = "picture";
    std::string theme = "andromeda";
    bool seconds = false;
    bool stacked = false;
    bool depth = true;
    std::vector<std::string> row;
    std::vector<GridWidgetState> widgets;
    // How the lock screen drew the clock whose size or place it chose itself, for the tile alone.
    struct Drawn {
      // Shares of the screen's height, and of both its sides for the middle of the digits.
      float size = 0.0F;
      float x = 0.5F;
      float y = 0.3F;
      int weight = 0;
      std::string variations;
      bool operator==(const Drawn&) const = default;
    };
    std::optional<Drawn> drawn;

    bool operator==(const ScreenLook&) const = default;
  };

  // In logical px before the UI scale.
  struct LookScreen {
    float width = 0.0F;
    float height = 0.0F;
    bool operator==(const LookScreen&) const = default;
  };

  // The ready-made look at `index` of looks(), with the picture's colours, laid out for `screen`.
  [[nodiscard]] ScreenLook readyLook(std::size_t index, const PictureColours& colours, const LookScreen& screen);

  // The lock screen as it is. `widgets`: those placed on the screen.
  [[nodiscard]] ScreenLook
  lockScreenLook(const LockscreenConfig& lock, std::optional<std::string> picture, std::vector<GridWidgetState> widgets);
  [[nodiscard]] ScreenLook desktopLook(std::optional<std::string> picture, std::vector<GridWidgetState> widgets);

  // `look` as the other side can show it: the clock becomes a widget or stops being one, and what the lock screen does
  // not show, or shows only the name of, stays away.
  [[nodiscard]] ScreenLook onSide(ScreenLook look, Side side);
  // Puts the clock of a look of the lock screen's side on `lock`, and for Holds::Screen all that stands round it but the
  // picture and the widgets.
  void wear(const ScreenLook& look, LockscreenConfig& lock);
  // False for a picture whose file is gone: the one in use stays then.
  [[nodiscard]] bool pictureIsThere(const std::string& picture);
  // The widgets of `look` under ids no other widget has, on `output`.
  [[nodiscard]] std::vector<GridWidgetState> widgetsOf(const ScreenLook& look, const std::string& output);

  // The same but for the ids, the screens and what rounding does to a place. A look without a picture is the same with
  // any.
  [[nodiscard]] bool sameScreen(const ScreenLook& a, const ScreenLook& b);
  // Whether the clock of `look` is this one, as far as its side can show it.
  [[nodiscard]] bool hasClock(const ScreenLook& look, const ClockLook& clock);

  // As the config keeps it. lookFrom() also reads the form of editor::keptText(); nullopt for a text that is none, or
  // that a newer version wrote.
  [[nodiscard]] std::string textOf(const ScreenLook& look);
  [[nodiscard]] std::optional<ScreenLook> lookFrom(std::string_view text);

} // namespace editor
