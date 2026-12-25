#pragma once

#include <array>
#include <cstdint>

namespace desk {

  // Finder's tag colours, 0xRRGGBB: Files' tags and the notebook dots of Notes.
  inline constexpr std::array<std::uint32_t, 6> kTagColors = {0xd93025, 0xe46b2c, 0xe6c229,
                                                              0x1a7f37, 0x5147e5, 0x8a4fd8};

} // namespace desk
