#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

class StateStore;

namespace viewer {

  // A page that a new document starts from; the first one is empty.
  struct Starter {
    std::filesystem::path path;
    std::string name; // also the name that the first save offers
    std::string note;
  };
  [[nodiscard]] std::vector<Starter> starters();

  // A new document is a file from the start, in a folder of its own among what the Viewer keeps for itself, until the
  // first save asks where it goes. So what is typed in it is kept as in any other file.
  // A copy of `from` with this name; empty when it can't be made.
  [[nodiscard]] std::filesystem::path makeNew(const StateStore& state, const std::filesystem::path& from, const std::string& name);
  // Whether a file is one that was made so and not saved yet.
  [[nodiscard]] bool isNew(const StateStore& state, const std::filesystem::path& path);
  // It has a place of its own now, or nobody wants it.
  void dropNew(const StateStore& state, const std::filesystem::path& path);
  // Drops the ones nobody came back to for a week, but none of `kept`.
  void clearNew(const StateStore& state, const std::vector<std::filesystem::path>& kept);

} // namespace viewer
