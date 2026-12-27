#pragma once

#include "media_facts.h"
#include "ui/files/photo_grid.h"

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct FileInfo;

// The Photos library: every photo and video below one folder and the photos found elsewhere, the one taken last first,
// and what the library page makes of them. Everything stays on this computer: a place is a photo's own position looked up in the bundled list.
struct LibraryPhoto {
  std::shared_ptr<const FileInfo> row; // its name is the whole path; its addedNs is when the photo was taken
  std::int64_t taken = 0;              // seconds since the epoch
  float aspect = 1.5F;
  int seconds = -1; // of a video
  bool video = false;
  bool raw = false;
  std::ptrdiff_t still = -1; // the video half of a Live Photo: the index of its photo, which stands for both
  std::string place;         // "Pokhara, Nepal"; empty: the photo has no position, or none is near
  std::tm day{};             // when it was taken, in local time
  std::string words;         // what a search looks in: month, year, place, camera, folder and name, case folded
};

namespace photo_library {
  using Photos = std::vector<LibraryPhoto>;

  // The place name of a position; a parameter so that the tests need no map.
  using PlaceOf = std::function<std::string(double latitude, double longitude)>;

  // A picture or video outside the folder, which counts if photo_rule says that it is a photo. `below` is the home folder
  // or the drive it is on.
  struct Found {
    std::filesystem::path file;
    std::filesystem::path below;
  };
  struct Sources {
    std::filesystem::path folder; // everything in it counts, whatever it is
    std::vector<Found> found;
    std::vector<std::filesystem::path> roots; // where `found` was looked for: the home folder and the drives that are here
  };

  // Reads on a worker thread and answers on the main loop; `alive` expired = the caller is gone and `done` does not run.
  // `folders` holds every folder read, for watching. A long first look answers more than once: with `more` set there are
  // photos still to come.
  struct Answer {
    std::shared_ptr<const Photos> photos;
    std::vector<std::filesystem::path> folders;
    bool more = false;
  };
  using Done = std::function<void(Answer)>;
  void load(Sources sources, std::weak_ptr<bool> alive, Done done);

  // The work itself, on the calling thread. `cache` keeps what was read from each file, so that the next time only new
  // and changed files are opened; empty = no cache. `soFar` gets the answers before the last.
  [[nodiscard]] Answer read(const Sources& sources, const std::filesystem::path& cache, const PlaceOf& placeOf,
                            const std::weak_ptr<bool>& alive, const Done& soFar = {});

  enum class Tab : std::uint8_t { All, Starred, Videos, Places };
  struct Ask {
    Tab tab = Tab::All;
    std::string text; // every word has to be in the photo's month, year, place, camera, folder or name
    std::function<bool(const std::filesystem::path&)> starred;
    std::time_t now = 0; // for Today and Yesterday
  };
  // What the page shows for `ask`: days, or places with the photos taken there last. `rows` is every photo that fits,
  // with the videos of Live Photos: what the Gallery steps through.
  struct Page {
    std::shared_ptr<const PhotoGrid::Data> data;
    std::vector<std::shared_ptr<const FileInfo>> rows;
  };
  [[nodiscard]] Page page(const Photos& photos, const Ask& ask);
} // namespace photo_library
