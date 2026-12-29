#pragma once

#include "layout/layout_mode.h"

#include <memory>

namespace andromeda {

  class Layout;

  [[nodiscard]] std::unique_ptr<Layout> createLayout(LayoutMode mode);

} // namespace andromeda
