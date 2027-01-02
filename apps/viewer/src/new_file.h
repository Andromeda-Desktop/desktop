#pragma once

#include "helper_client.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace viewer {

  // A file that takes its name once it is whole.
  class NewFile {
  public:
    // Null when none can be made there, or it cannot take the group and mode of the file it replaces.
    static std::shared_ptr<NewFile> at(const std::filesystem::path& target);
    [[nodiscard]] int fd() const noexcept { return m_fd.get(); }
    // `written`: all of it is there. `done` runs on the loop thread.
    static void finish(std::shared_ptr<NewFile> file, bool written, std::function<void(bool ok)> done);

    NewFile(int fd, std::string temp, std::filesystem::path target) : m_fd(fd), m_temp(std::move(temp)), m_target(std::move(target)) {}

  private:
    preview::SharedFd m_fd;
    std::string m_temp;
    std::filesystem::path m_target;
  };

  // Gives the file in `fd`, before it takes the place of `target`, what a save keeps of the person's file: its tags
  // (user.* attributes) and access list. False when one cannot be kept; true when there is no file of theirs to keep.
  [[nodiscard]] bool keepAttributes(const std::filesystem::path& target, int fd);
  // A name nothing has yet: "Trail guide", "Trail guide 2".
  [[nodiscard]] std::filesystem::path freeName(const std::filesystem::path& wanted);
  // Where a file waits for the mail app or the phone that reads it later: those of the day before are gone.
  [[nodiscard]] std::filesystem::path placeToSend(const std::string& name);
  // A place for a new file beside others: their folder, or Documents where nobody may write in that.
  [[nodiscard]] std::filesystem::path writableFolder(const std::filesystem::path& folder);
  // The files in a folder that `keep` takes, as a person would count them.
  [[nodiscard]] std::vector<std::filesystem::path> filesIn(const std::filesystem::path& folder, const std::function<bool(const std::filesystem::path&)>& keep);
  // Opens the folder of a file with the file picked out.
  void showInFiles(const std::filesystem::path& path);

} // namespace viewer
