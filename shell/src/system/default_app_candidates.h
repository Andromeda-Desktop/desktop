#pragma once

#include "system/default_apps.h"

#include <span>
#include <vector>

struct DesktopEntry;

namespace default_apps {

  // Desktop entries that either declare the category's MimeType or, failing that, fall back to its
  // main Categories= group (many file managers and terminals declare neither MimeType).
  [[nodiscard]] std::vector<const DesktopEntry*>
  candidatesForCategory(std::span<const DesktopEntry> entries, Category category);

} // namespace default_apps
