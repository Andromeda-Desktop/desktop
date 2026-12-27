#pragma once

#include "crop_frame.h"
#include "cut_list.h"
#include "cut_pictures.h"
#include "platform/input_events.h"
#include "player_session.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CutPanel;

// A video being cut. It has a player of its own that plays the pieces as they will be, over the one of the window: that
// one keeps its file and its place, and is there again when the cutting ends.
struct CutSession {
  CutSession(CutList pieces, std::function<void()> picturesChanged) : list(std::move(pieces)), pictures(std::move(picturesChanged)) {}
  ~CutSession() { stopSaving(); }
  CutSession(const CutSession&) = delete;
  CutSession& operator=(const CutSession&) = delete;

  void stopSaving() {
    if (saving.has_value()) {
      *saving->stop = true;
      saving->ended.wait_for(std::chrono::seconds(3)); // it looks at each packet; the half-written file goes with it
      saving.reset();
    }
  }

  // The piece whose picture is in the window.
  [[nodiscard]] const CutPiece& shown() const {
    if (oneFile) {
      for (const CutPiece& piece : list.pieces()) {
        if (piece.file == loaded) {
          return piece;
        }
      }
    }
    return list.pieces()[list.at(at).piece];
  }

  CutList list;
  CutPictures pictures;
  PlayerSession preview;
  CutPanel* panel = nullptr; // on screen
  CropFrame* frame = nullptr;
  bool cropping = false; // the whole picture shows, with the frame over it
  CropShape shape;       // that the frame keeps

  std::string loaded;          // what the preview has: the pieces, or the file of the one whose end is dragged
  bool oneFile = false;        // the latter: its times are not the new video's
  double at = 0.0;             // of the new video
  std::optional<double> wanted; // the newest place asked for, until the preview can take it
  bool playing = false;        // before an end was taken hold of
  bool asking = false;         // a worker looks for a picture's time
  std::vector<KeyboardEvent> early; // keys that came before the panel was there
  std::deque<std::function<void()>> next; // what was asked for meanwhile: keys pressed quickly all count

  struct Saving {
    std::shared_ptr<std::atomic<bool>> stop = std::make_shared<std::atomic<bool>>(false);
    std::future<void> ended;
    std::filesystem::path to;
    std::chrono::steady_clock::time_point began;
    double progress = 0.0;
    std::string left;
  };
  std::optional<Saving> saving;
  std::shared_ptr<int> alive = std::make_shared<int>(0);
};
