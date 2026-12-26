#pragma once

#include "dbus/picture_text/picture_text.h"

#include <cstdint>
#include <span>
#include <vector>

namespace viewer {

  // What the helper takes with ScanKeep after a page's own bytes: the words of a scan and where each stands in its
  // picture. A line whose words the reader did not tell apart goes in whole.
  void putWords(std::vector<std::uint8_t>& body, std::span<const picture_text::Line> lines);

} // namespace viewer
