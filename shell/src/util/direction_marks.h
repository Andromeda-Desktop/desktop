#pragma once

#include <cstddef>
#include <string>
#include <string_view>

// Without the marks that turn the direction of text around: with one, the name of a file or a sender from outside can
// end in ".jpg" on screen and in ".desktop" on the disk.
[[nodiscard]] inline std::string withoutDirectionMarks(std::string_view text) {
  std::string out;
  for (std::size_t i = 0; i < text.size();) {
    const std::string_view two = text.substr(i, 2);
    const std::string_view three = text.substr(i, 3);
    const auto last = three.size() == 3 ? static_cast<unsigned char>(three[2]) : 0;
    if (two == "\xD8\x9C") {
      i += 2;
    } else if ((three.starts_with("\xE2\x80") && (last == 0x8E || last == 0x8F || (last >= 0xAA && last <= 0xAE)))
               || (three.starts_with("\xE2\x81") && last >= 0xA6 && last <= 0xA9)) {
      i += 3;
    } else {
      out += text[i++];
    }
  }
  return out;
}
