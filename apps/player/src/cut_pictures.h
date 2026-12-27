#pragma once

#include "video_cut.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <vector>

// The small pictures of the strip. A worker reads the wanted ones a few at a time; until one is there the nearest one of
// the same file and view stands in for it.
class CutPictures {
public:
  // What a picture is of: the same time of a file can be seen in more than one view.
  struct Source {
    std::filesystem::path file;
    video_cut::View view;
    bool operator==(const Source&) const = default;
  };
  struct Wanted {
    Source source;
    double time = 0.0;
    double slack = 0.0; // seconds that the picture may be early
    int width = 0;
    int height = 0;
  };
  struct Found {
    const video_cut::Picture* picture = nullptr;
    std::int64_t stamp = -1; // tells one picture of a file from another
  };

  explicit CutPictures(std::function<void()> changed) : m_changed(std::move(changed)) {}
  ~CutPictures() { *m_stop = true; }
  CutPictures(const CutPictures&) = delete;
  CutPictures& operator=(const CutPictures&) = delete;

  [[nodiscard]] Found find(const Source& source, double time) const;
  // All that the strip shows now, in the order to read them; replaces what was wanted before.
  void want(std::vector<Wanted> wanted);

private:
  void read();

  struct Known {
    Source source;
    std::map<std::int64_t, video_cut::Picture> pictures; // by milliseconds
  };
  [[nodiscard]] const Known* known(const Source& source) const;

  std::vector<Known> m_known; // a handful
  std::size_t m_count = 0;
  std::vector<Wanted> m_wanted;
  bool m_reading = false;
  std::function<void()> m_changed;
  std::shared_ptr<std::atomic<bool>> m_stop = std::make_shared<std::atomic<bool>>(false);
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
