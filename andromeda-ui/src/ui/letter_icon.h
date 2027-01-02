#pragma once

#include <string>
#include <string_view>

// The icon of an app that brings none: a key with the first letter of its name. The color comes from the name too, so an
// app looks the same everywhere. An id like "org.example.Player" stands for its last part.
namespace letter_icon {

  // The letter on the key, in upper case, with the marks that belong to it ("ने"); "" for a name without one.
  [[nodiscard]] std::string letterOf(std::string_view name);
  // Which of the eight colors.
  [[nodiscard]] std::size_t colorOf(std::string_view name);
  // The icon as an SVG; "" for a name without a letter that a font can draw.
  [[nodiscard]] std::string svg(std::string_view name);
  // The icon as an image source (a data URI, which every image loads in place of a path); "" when there is none.
  [[nodiscard]] std::string source(std::string_view name);

} // namespace letter_icon
