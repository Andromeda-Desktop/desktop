#pragma once

#include <algorithm>
#include <filesystem>
#include <optional>
#include <utility>
#include <vector>

namespace viewer {

  class DocumentInput {
  public:
    [[nodiscard]] static DocumentInput singleFile(const std::filesystem::path& path) { return {path, std::nullopt}; }

    [[nodiscard]] static DocumentInput desktopPath(const std::filesystem::path& path) {
#if defined(__linux__)
      return {path, path.parent_path()};
#else
      return singleFile(path);
#endif
    }

    [[nodiscard]] const std::filesystem::path& path() const { return m_path; }

    template <typename IsImage>
    [[nodiscard]] std::vector<std::filesystem::path> imageNeighbours(IsImage isImage) const {
      std::vector<std::filesystem::path> result;
      if (!m_folder) {
        return result;
      }
      std::error_code error;
      for (std::filesystem::directory_iterator it(*m_folder, error), end; it != end && !error; it.increment(error)) {
        std::error_code statError;
        if (it->is_regular_file(statError) && isImage(it->path())) {
          result.push_back(it->path());
        }
      }
      std::ranges::sort(result);
      return result;
    }

  private:
    DocumentInput(const std::filesystem::path& path, std::optional<std::filesystem::path> folder)
        : m_path(path), m_folder(std::move(folder)) {}

    std::filesystem::path m_path;
    std::optional<std::filesystem::path> m_folder;
  };

} // namespace viewer
