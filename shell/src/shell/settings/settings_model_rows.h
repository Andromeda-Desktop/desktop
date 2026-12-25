#pragma once

#include "i18n/i18n.h"
#include "models/model_list.h"
#include "shell/settings/settings_registry.h"

// What the rows of downloadable models share: the speech voices and languages, and the picture text scripts.
namespace settings::registry_detail {

  // The one thing that can be done with the model now; an included one has none (no label).
  template <typename Client>
  [[nodiscard]] ButtonSetting modelButton(ModelList<Client>& list, const typename Client::Model& model) {
    const auto button = [&list, &model](const char* labelKey, bool takeAway) {
      return ButtonSetting{.label = i18n::tr(labelKey), .action = [&list, name = model.name, takeAway] {
                             if (takeAway) {
                               list.remove(name);
                             } else {
                               list.download(name);
                             }
                           }};
    };
    switch (model.state) {
    case ModelState::Included:
      break;
    case ModelState::Absent:
      return button("settings.accessibility.download", false);
    case ModelState::Loading:
      return button("settings.accessibility.cancel-download", true);
    case ModelState::Ready:
      return button("settings.accessibility.remove", true);
    case ModelState::Broken:
      return button("settings.accessibility.download-again", false);
    }
    return {};
  }

  // Instead of the model rows while the service cannot be reached.
  template <typename Client> [[nodiscard]] ButtonSetting modelRetryButton(ModelList<Client>& list) {
    return ButtonSetting{.label = i18n::tr("settings.accessibility.try-again"), .action = [&list] { list.refresh(); }};
  }

} // namespace settings::registry_detail
