#pragma once

#include "i18n/i18n.h"
#include "shell/desktop/desktop_file_ops.h"
#include "shell/live_activity/live_activity.h"

#include <array>
#include <cmath>
#include <string>
#include <string_view>

// What a running file job says in the island and in a live place. The buttons and the click are the caller's. `watched`:
// someone else sees the screen, so no file is named.
[[nodiscard]] inline LiveActivity fileJobFace(const DesktopFileOps::Progress& job, bool watched) {
  using Kind = DesktopFileOps::Kind;
  using State = DesktopFileOps::State;
  // By Kind.
  static constexpr std::array<std::string_view, 8> kTitles{"files-copy", "files-move",    "files-trash",   "files-delete",
                                                           "files-undo", "files-restore", "files-extract", "files-compress"};
  static constexpr std::array<std::string_view, 8> kStates{"place-copying",  "place-moving",     "place-trashing",
                                                           "place-deleting", "place-undoing",    "place-restoring",
                                                           "place-extracting", "place-compressing"};
  const auto key = [](std::string_view name) { return "live-activity." + std::string(name); };
  const auto kind = static_cast<std::size_t>(job.kind);
  const auto items = static_cast<long>(job.items);
  const std::string file = watched ? std::string() : job.current;
  const std::string percent = std::to_string(std::lround(job.fraction * 100.0F));
  LiveActivity face{
      .key = "files-" + job.path,
      .glyph = job.kind == Kind::Trash || job.kind == Kind::Delete ? "trash" : "files",
      .title = i18n::trp(key(kTitles[kind]), items),
      .subtitle = file,
      // A place has room for about ten letters beside its button.
      .placeTitle = i18n::tr(key(kStates[kind])),
      .placeSubtitle = i18n::tr("live-activity.place-percent", "percent", percent),
      .progress = job.fraction,
      .appId = "dev.andromeda.Files",
  };
  if (items == 0) {
    face.title = i18n::tr("live-activity.files-counting");
    face.placeSubtitle = face.title;
  } else if (items == 1 && !file.empty()) {
    face.placeTitle = file;
  } else if (items < 1000) { // a longer number would be cut, and a cut number is a wrong one
    face.placeSubtitle =
        i18n::tr("live-activity.place-percent-of", "percent", percent, "count", std::to_string(items));
  }
  if (job.state == State::Paused) {
    face.placeSubtitle = i18n::tr("live-activity.place-paused", "percent", percent);
  }
  if (job.state == State::Asks) {
    face.subtitle = i18n::tr("live-activity.place-asks-in-files");
    face.placeTitle = i18n::tr("live-activity.place-asks");
    face.placeSubtitle = file;
    face.progress.reset(); // a pill has one line, and how far it is does not matter while it waits for an answer
  }
  return face;
}
