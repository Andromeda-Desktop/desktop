#pragma once

#include "capture/capture_session.h"
#include "render/core/picture_compose.h"

#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <vector>

// Which parts of the held screens make the pictures of a target, at the screens' own resolution.
namespace capture {

  // What a still holds, without its pixels. `source` indexes `sources`.
  struct Scene {
    struct Screen {
      // The connector name.
      std::string name;
      // In global logical coordinates.
      LogicalRect logical;
      // Buffer pixels for each logical one.
      double scale = 1.0;
      std::size_t source = 0;
    };
    struct Window {
      std::string identifier;
      LogicalRect box;
      std::size_t source = 0;
    };
    struct Pointer {
      // In global logical coordinates; the hotspot is in source pixels.
      int x = 0;
      int y = 0;
      int hotspotX = 0;
      int hotspotY = 0;
      std::size_t source = 0;
    };
    std::vector<picture::Source> sources;
    std::vector<Screen> screens;
    std::vector<Window> windows;
    // The pointer as a layer of its own, at the size it has on its screen.
    std::optional<Pointer> pointer;
  };

  struct PlannedPicture {
    // The screen that the picture shows; empty for a picture of anything else.
    std::string output;
    // Without the pointer.
    picture::Layout layout;
    // Goes on top of `layout`; nothing when the pointer is not in the picture.
    std::optional<picture::Layer> pointer;
    // Picture pixels for each logical one.
    double scale = 1.0;
  };

  // One picture, or one for each screen of an EachScreenTarget. Screens of different scales are joined at the highest.
  // The error is for the user.
  [[nodiscard]] std::expected<std::vector<PlannedPicture>, std::string>
  planPictures(const Scene& scene, const capture_session::Target& target);

} // namespace capture
