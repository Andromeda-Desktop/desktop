#pragma once

#include "util/chrome_hiding.h"

#include <vector>

class CompositorPlatform;
struct wl_output;

namespace shell {

  [[nodiscard]] std::vector<ChromeRect> chromeWindowRects(const CompositorPlatform& platform, wl_output* output);

} // namespace shell
