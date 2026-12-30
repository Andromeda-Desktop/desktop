#pragma once

#include <optional>

// Whether Vulkan video decoding would run on the processor. FFmpeg decodes on the first Vulkan device; without a
// graphics card that is Mesa's lavapipe, which is slower than the normal decoders and can crash.
namespace software_vulkan {
  // Loads the Vulkan drivers at the first call (up to 80 ms), so for a worker; later calls return at once.
  bool ask();
  // The answer once ask() has it.
  [[nodiscard]] std::optional<bool> known() noexcept;
} // namespace software_vulkan
