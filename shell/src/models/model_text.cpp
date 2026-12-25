#include "models/model_text.h"

#include "i18n/i18n.h"

#include <algorithm>

std::string modelSizeText(std::uint64_t bytes) {
  return i18n::tr(
      "settings.accessibility.megabytes", "value",
      std::to_string(std::max<std::uint64_t>(1, (bytes + 500'000) / 1'000'000))
  );
}

std::string modelFailureText(ModelFailure failure, const std::string& size) {
  switch (failure) {
  case ModelFailure::Offline:
    return i18n::tr("settings.accessibility.failed-offline", "size", size);
  case ModelFailure::NoSpace:
    return i18n::tr("settings.accessibility.failed-space", "size", size);
  case ModelFailure::Checksum:
    return i18n::tr("settings.accessibility.damaged");
  case ModelFailure::Failed:
    break;
  }
  return i18n::tr("settings.accessibility.failed", "size", size);
}
