#pragma once

#include "capture/code_reader.h"

namespace capture {

  // Named without its C++ signature, so that the shell finds it; built with the shell, so both sides know the types.
  extern "C" __attribute__((visibility("default"))) std::expected<std::vector<ReadCode>, CodeReadError>
  engineReadCodes(const ScreencopyImage& picture, const std::optional<PictureArea>& area, const std::stop_token& stop);

} // namespace capture
