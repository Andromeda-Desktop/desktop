#pragma once

#include "helper_client.h"
#include "image_loader.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

class AppLoop;

namespace viewer {

  class NewFile;

  // A new PDF with a page for each picture, written to `target`.
  class NewScans {
  public:
    // `path` is empty when none could be written; `left`: pictures that could not be read.
    using Done = std::function<void(const std::filesystem::path& path, std::size_t left)>;
    NewScans(AppLoop& loop, std::vector<std::filesystem::path> pictures, std::filesystem::path target, Done done);
    ~NewScans();
    NewScans(const NewScans&) = delete;
    NewScans& operator=(const NewScans&) = delete;

    void start();

    // The pictures in a folder, as a person would count them.
    [[nodiscard]] static std::vector<std::filesystem::path> picturesIn(const std::filesystem::path& folder);
    // Where the PDF of these goes: "Receipts.pdf" beside the folder Receipts, and pictures that were picked out get the
    // name of theirs, in it; one alone keeps its own. A folder nobody may write to: the Documents folder.
    [[nodiscard]] static std::filesystem::path place(const std::vector<std::filesystem::path>& pictures, bool wholeFolder);

  private:
    void next();
    void put(preview::HelperMsg msg, int fd);
    void save();
    void end(const std::filesystem::path& path);

    AppLoop& m_loop;
    std::vector<std::filesystem::path> m_pictures;
    std::filesystem::path m_target;
    Done m_done;
    std::unique_ptr<preview::HelperClient> m_helper;
    std::shared_ptr<preview::SharedFd> m_empty;
    preview::ImageDecoder m_decoder;
    std::size_t m_at = 0;
    std::uint32_t m_in = 0; // pages
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
