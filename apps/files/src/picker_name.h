#pragma once

#include "i18n/i18n.h"

#include <string>

namespace picker {
  inline std::string nameError(const std::string& name) {
    if (name.empty()) {
      return i18n::tr("files.picker.name-empty");
    }
    if (name.find('/') != std::string::npos || name.find('\0') != std::string::npos) {
      return i18n::tr("files.picker.name-slash");
    }
    if (name == "." || name == "..") {
      return i18n::tr("files.picker.name-reserved");
    }
    if (name.size() > 255) {
      return i18n::tr("files.picker.name-long");
    }
    return {};
  }
} // namespace picker
