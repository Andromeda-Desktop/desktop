#pragma once

#include "i18n/i18n.h"
#include "shell/desktop/desktop_file_ops.h"
#include "shell/live_activity/live_activity.h"

#include <array>
#include <cmath>
#include <string>
#include <string_view>

// What a running file job says in the island and in a live place. The buttons and the click are the caller's.
[[nodiscard]] inline LiveActivity fileJobFace(const DesktopFileOps::Progress& job) {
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
  const std::string percent = std::to_string(std::lround(job.fraction * 100.0F));
  LiveActivity face{
      .key = "files-" + job.path,
      .glyph = job.kind == Kind::Trash || job.kind == Kind::Delete ? "trash" : "files",
      .title = i18n::trp(key(kTitles[kind]), items),
      .subtitle = job.current,
      .placeTitle = i18n::trp("live-activity.place-items", items),
      .placeSubtitle = i18n::tr(key(job.state == State::Paused ? "place-paused" : kStates[kind]), "percent", percent),
      .progress = job.fraction,
      .appId = "dev.andromeda.Files",
  };
  if (items == 0) {
    face.title = i18n::tr("live-activity.files-counting");
    face.placeTitle = face.title;
  } else if (items == 1 && !job.current.empty()) {
    face.placeTitle = job.current;
  }
  if (job.state == State::Asks) {
    face.subtitle = i18n::tr("live-activity.place-asks");
    face.placeSubtitle = face.subtitle;
    if (!job.current.empty()) {
      face.placeTitle = job.current;
    }
  }
  return face;
}
