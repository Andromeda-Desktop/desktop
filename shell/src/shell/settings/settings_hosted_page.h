#pragma once

#include "ui/controls/flex.h"

#include <memory>

namespace control_center {
  class DetailPage;
}

namespace settings {

  // A Control Center detail page drawn in the Settings column, at its natural height: the column scrolls, not the
  // page. `page` outlives the node; call DetailPage::detach() before the node is dropped.
  [[nodiscard]] std::unique_ptr<Flex> hostedPage(control_center::DetailPage& page, float scale);

} // namespace settings
