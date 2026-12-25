#pragma once

#include "i18n/i18n.h"
#include "launcher/store_provider.h"
#include "shell/live_activity/live_activity.h"

#include <cmath>
#include <string>

// What apps that install say in the island and in a live place: one by its name, several as one item with how far they
// all are. The button and the click are the caller's. `watched`: someone else sees the screen, so no app is named.
[[nodiscard]] inline LiveActivity storeInstallFace(const StoreProvider::Installing& now, bool watched) {
  const std::string percent =
      now.progress.has_value() ? std::to_string(static_cast<int>(std::floor(*now.progress * 100.0F))) : std::string();
  const bool named = now.count == 1 && !now.name.empty() && !watched;
  LiveActivity face{
      .key = "store-install",
      .glyph = "download",
      .title = named ? i18n::tr("live-activity.install-one", "name", now.name)
                     : i18n::trp("live-activity.install", static_cast<long>(now.count)),
      .subtitle = percent.empty() ? i18n::tr("launcher.store.waiting") : i18n::tr("live-activity.place-percent", "percent", percent),
      .placeTitle = named ? now.name : i18n::tr("live-activity.place-installing"),
      .progress = now.progress,
      // At rest it is a glyph beside the clock, so a message, a low battery or an alarm still shows.
      .compact = LiveActivity::Compact::Status,
      .appId = "dev.andromeda.AppStore",
  };
  face.placeSubtitle = now.count > 1 && !percent.empty()
      ? i18n::tr("live-activity.place-percent-of", "percent", percent, "count", std::to_string(now.count))
      : face.subtitle;
  return face;
}
