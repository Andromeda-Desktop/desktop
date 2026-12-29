#include "layout/create_layout.h"

#include "layout/dwindle.h"
#include "layout/floating.h"
#include "layout/master.h"
#include "layout/scrolling.h"

#include <memory>
#include <utility>

namespace andromeda {

  std::unique_ptr<Layout> createLayout(LayoutMode mode) {
    switch (mode) {
    case LayoutMode::Dwindle:
      return std::make_unique<DwindleLayout>();
    case LayoutMode::Master:
      return std::make_unique<MasterStackLayout>();
    case LayoutMode::Scrolling:
      return std::make_unique<ScrollingLayout>();
    case LayoutMode::Floating:
      return std::make_unique<FloatingLayout>();
    }
    std::unreachable();
  }

} // namespace andromeda
