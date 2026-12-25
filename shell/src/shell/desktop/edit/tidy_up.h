#pragma once

#include "render/core/image_file_loader.h"
#include "shell/desktop/widget_grid.h"
#include "shell/desktop/widget_layout.h"

#include <cstdint>
#include <span>
#include <vector>

namespace desktop_edit {

  // One byte per pixel, top row first; values at or above kSubjectThreshold mark the wallpaper's subject.
  struct SubjectMask {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> alpha;

    [[nodiscard]] bool empty() const noexcept {
      return width <= 0
          || height <= 0
          || alpha.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    }

    bool operator==(const SubjectMask&) const = default;
  };

  inline constexpr std::uint8_t kSubjectThreshold = 128;

  // Places `items` on calm cells of `screen`, largest first and keeping order, avoiding `subject` when room exists.
  [[nodiscard]] std::vector<desktop_widgets::GridItem> tidyUp(
      std::span<const desktop_widgets::GridItem> items, const desktop_widgets::LayoutScreen& screen,
      const LumaGrid& luma, const SubjectMask* subject = nullptr
  );

} // namespace desktop_edit
