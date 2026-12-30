#pragma once

#include <string>
#include <utility>

// Where the last loaded file was left: what is saved for the next time it opens. It outlasts Stop.
struct ResumePlace {
  std::string path;
  double position = 0.0;
  double duration = 0.0;
  bool eof = false;
  bool video = false;

  // `now` is what mpv reports. A file that opens or leaves has no position and reads 0: only the one already followed
  // keeps its place then, no other gets one.
  void follow(ResumePlace now, bool positionKnown) {
    if (now.path.empty() || now.duration <= 0.0 || (!positionKnown && now.path != path)) {
      return;
    }
    if (!positionKnown) {
      now.position = position;
    }
    *this = std::move(now);
  }
};
