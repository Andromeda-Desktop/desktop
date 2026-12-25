#pragma once

#include "look.h"
#include "markup/annotation_document.h"
#include "markup/picture.h"

#include <filesystem>
#include <memory>
#include <string>

namespace markup_app {

  // One picture in the window with everything done to it. An earlier picture that is left keeps its marks until the
  // window closes.
  struct Shot {
    std::shared_ptr<const markup::Picture> picture;
    std::string title;
    std::filesystem::path path; // empty: the shell handed it over
    double unit = 1.0;          // unitFor() of the picture
    markup::AnnotationDocument document;
    Look look;

    // The size in units, which the marks are placed in.
    [[nodiscard]] double width() const { return picture->width / unit; }
    [[nodiscard]] double height() const { return picture->height / unit; }
    [[nodiscard]] markup::AnnotationRect whole() const {
      return {.x = 0, .y = 0, .width = width(), .height = height()};
    }
    [[nodiscard]] bool changed() const {
      return !document.annotations().empty() || document.crop().has_value() || look != Look{};
    }
  };

} // namespace markup_app
