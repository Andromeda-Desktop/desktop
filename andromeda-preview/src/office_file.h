#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace preview {

  // Whether a file is one of these, by its content type.
  [[nodiscard]] bool isOfficeFile(const std::filesystem::path& path);

  // The PDF that LibreOffice makes of a Word, Excel, PowerPoint or OpenDocument file.
  struct OfficePdf {
    std::filesystem::path path; // in the cache; empty when there is none
    bool missing = false;       // LibreOffice is not on this computer
    bool locked = false;        // it opens with a password, and this was none or a wrong one
  };

  // Makes it once for each path, size and time of a change, and one at a time: it takes seconds, so not on the main
  // thread. A table wider than its page is set across a wide one instead of cut into several. One that opened with a
  // password is the caller's to remove: it does not stay in the cache.
  [[nodiscard]] OfficePdf officePdf(const std::filesystem::path& source, const std::string& password = {});

  // How LibreOffice is started: from the distribution, or from Flathub. Empty: it is not here.
  [[nodiscard]] std::string officeProgram();

  // The address that runs the module's Make() on a file. Its name may hold anything, and must stay a name.
  [[nodiscard]] std::string officeMacroUrl(const std::filesystem::path& source, const std::filesystem::path& target);

} // namespace preview
