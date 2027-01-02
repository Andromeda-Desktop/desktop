#pragma once

#include "shell/desktop/widget_layout.h"
#include "shell/editor/screen_look.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

class WidgetGallery;

namespace editor {

  // The looks of one side of the editor: the screen as it was before them, the ones the user keeps and the ready-made
  // ones, and their tiles.
  class LookShelf {
  public:
    enum class Kind : std::uint8_t { Before, Kept, Ready };

    struct Widget {
      // For WidgetGallery::sample().
      std::string key;
      GridWidgetState widget;
      desktop_widgets::WidgetExtent box;
      float x = 0.5F;
      float y = 0.5F;
    };

    struct Shown {
      Kind kind = Kind::Ready;
      ScreenLook look;
      std::string name;
      // In the list of its kind, as the config or looks() has it.
      std::size_t index = 0;
      // As the tile shows it.
      std::optional<ClockLook> clock;
      float clockX = 0.5F;
      float clockY = 0.3F;
      bool behind = false;
      std::vector<Widget> widgets;
    };

    struct From {
      Side side = Side::Desktop;
      std::vector<std::string> kept;
      // Empty: no look was put on yet.
      std::string before;
      PictureColours colours;
      LookScreen screen;
      bool operator==(const From&) const = default;
    };

    // Reads them anew where `from` is another one.
    void show(From from);
    [[nodiscard]] const std::vector<Shown>& looks() const noexcept { return m_looks; }
    // Which of them the screen is; -1: none. `picture`: the file that `now` shows, where it names the desktop's.
    [[nodiscard]] int worn(const ScreenLook& now, const std::string& picture) const;
    // What to keep as the screen before the looks once one is put on over `now`: `now` itself where the user changed
    // it, and otherwise what is kept already.
    [[nodiscard]] std::string beforeWith(const ScreenLook& now, const std::string& picture) const;
    // `accent`, `inkFrom` and `inkTo`: as for lookTile().
    void fill(LookTools& tools, WidgetGallery& gallery, Color accent, Color inkFrom, Color inkTo) const;

  private:
    [[nodiscard]] Shown shown(Kind kind, ScreenLook look, std::string name, std::size_t index) const;

    From m_from;
    std::vector<Shown> m_looks;
  };

} // namespace editor
