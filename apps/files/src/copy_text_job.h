#pragma once

#include "dbus/picture_text/picture_text_client.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// Copy Text (docs/copy-text.md): reads the pictures one after another and joins their text in their order.
class CopyTextJob {
public:
  struct Raster {
    picture_text::Picture picture;
    std::shared_ptr<const void> owner; // holds the pixels
  };
  struct Result {
    enum class Kind { Text, Nothing, Failed }; // Failed: none of the pictures could be read
    Kind kind = Kind::Nothing;
    std::string text;                  // Text: the pictures that have any, an empty line between
    std::size_t unread = 0;            // pictures that could not be read
    std::filesystem::path firstUnread; // the first of them
    std::vector<std::string> missing;  // models that are not on this computer and whose scripts the pictures have
  };
  struct Hooks {
    // nullopt: the picture cannot be decoded.
    std::function<void(const std::filesystem::path&, std::function<void(std::optional<Raster>)>)> decode;
    std::function<bool()> keepLineBreaks;
    std::function<void(std::size_t index, std::size_t count)> progress; // picture `index` is being read
    std::function<void(Result)> done; // at most once; may destroy the job
  };

  CopyTextJob(picture_text::Client& client, std::vector<std::filesystem::path> pictures, Hooks hooks);
  // Stops the read: no hook runs afterwards.
  ~CopyTextJob();
  CopyTextJob(const CopyTextJob&) = delete;
  CopyTextJob& operator=(const CopyTextJob&) = delete;

  void start() { next(); }

private:
  void next();
  void read(const Raster& raster);
  void skip(); // the picture being read cannot be: on to the next
  void finish(Result result);

  picture_text::Client& m_client;
  std::vector<std::filesystem::path> m_pictures;
  Hooks m_hooks;
  std::size_t m_at = 0;
  std::optional<picture_text::Client::ReadId> m_read;
  std::vector<picture_text::Line> m_lines; // of the picture being read
  std::vector<std::vector<picture_text::Line>> m_pages;
  std::vector<std::string> m_missing;
  std::size_t m_unread = 0;
  std::filesystem::path m_firstUnread;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true); // a decode outlives a cancelled job
};
