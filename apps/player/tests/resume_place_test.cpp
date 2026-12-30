#include "resume_place.h"

#include <cstdio>

namespace {
  int failures = 0;

  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  }

  ResumePlace talk(double position) { return {.path = "/talk.flac", .position = position, .duration = 3600.0}; }
  ResumePlace song(double position) { return {.path = "/song.flac", .position = position, .duration = 120.0}; }
} // namespace

int main() {
  // Another file was asked for, which clears the place; mpv still names the old one, whose position is gone.
  ResumePlace place;
  place.follow(talk(60.0), true);
  check(place.path == "/talk.flac" && place.position == 60.0, "a playing file is followed");
  place = {};
  place.follow(talk(0.0), false);
  check(place.path.empty(), "a file being left gets no place at 0");

  // The next file has a length before it has a position.
  place = {};
  place.follow(song(30.0), true);
  place.follow(talk(0.0), false);
  check(place.path == "/song.flac" && place.position == 30.0, "a file still opening gets no place at 0");
  place.follow(talk(60.0), true);
  check(place.path == "/talk.flac" && place.position == 60.0, "it is followed once its position is known");

  // Stop takes the position away before the path.
  place.follow(talk(0.0), false);
  check(place.position == 60.0, "a file being stopped keeps its place");
  place.follow({}, false);
  check(place.path == "/talk.flac" && place.position == 60.0, "the place outlasts the file");

  place.follow(talk(0.0), true);
  check(place.position == 0.0, "a file begun again is at its start");
  return failures == 0 ? 0 : 1;
}
