#pragma once

#include <algorithm>
#include <ranges>

namespace shell::dock {

  enum class PreviewAction { Close, Keep, Show };

  // The popup is parented to one dock surface. An app id alone never identifies its anchor.
  template <std::ranges::input_range Windows>
  [[nodiscard]] PreviewAction previewAction(
      bool parentAvailable, bool sameDockAndApp, const Windows* displayed, const Windows& available
  ) {
    if (!parentAvailable || std::ranges::empty(available)) {
      return PreviewAction::Close;
    }
    if (sameDockAndApp && displayed != nullptr
        && std::ranges::equal(*displayed, available, [](const auto& a, const auto& b) {
             // Some wlr toplevel identifiers are derived from app id and title, which need not be unique.
             return a.identifier == b.identifier && a.handle == b.handle && a.extHandle == b.extHandle
                 && a.order == b.order && a.title == b.title;
           })) {
      return PreviewAction::Keep;
    }
    return PreviewAction::Show;
  }

} // namespace shell::dock
