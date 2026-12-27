#pragma once

#include "helper_client.h"
#include "opened_file.h"
#include "tab_set.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace viewer {

  // The changes to a PDF that no file holds yet, on disk, so that they outlive the Viewer: in `folder` a copy of the
  // document as it was opened and the changes made to it since, in order. Only one of these has a folder at a time, in
  // any process; another finds nothing and keeps nothing. Every file is touched on the file-op thread.
  class UnsavedChanges {
  public:
    struct State {
      std::string path;                        // of the document
      std::optional<std::size_t> savedDepth;   // how many changes its file holds, when that is one of its states
      std::optional<FileId> file;              // the file a save goes over
      bool operator==(const State&) const = default;
    };
    struct Found {
      State state;
      std::unique_ptr<OpenedFile> document;
      std::vector<preview::HelperClient::Sent> changes;
      bool tried = false; // the Viewer ended before when it brought them back
    };

    explicit UnsavedChanges(std::filesystem::path folder);
    // Lets go of the folder; what is in it stays.
    ~UnsavedChanges();
    UnsavedChanges(const UnsavedChanges&) = delete;
    UnsavedChanges& operator=(const UnsavedChanges&) = delete;

    // What an earlier Viewer left, or null; on the main loop.
    void find(std::function<void(std::unique_ptr<Found> found)> done);
    // From here to the next keep(), a Viewer that ends has tried.
    void trying();
    // Adds changes to those on disk, or with `all` puts them in place of what is there.
    void keep(const State& state, int document, std::vector<preview::HelperClient::Sent> changes, bool all);
    // A file holds everything, or nobody wants it.
    void forget();

    // The documents with changes that wait in the folders of `parent` and were not tried yet. Clears what no document
    // needs any more.
    [[nodiscard]] static std::vector<std::filesystem::path> waiting(const std::filesystem::path& parent);

  private:
    struct Folder;
    std::shared_ptr<Folder> m_folder;
  };

  // In an unlocked vault: nothing of such a document may be written outside it.
  [[nodiscard]] bool inVault(int fd);
  // `mountinfo` as in /proc/self/mountinfo, `device` as "major:minor".
  [[nodiscard]] bool isVault(const std::string& mountinfo, const std::string& device);

} // namespace viewer
