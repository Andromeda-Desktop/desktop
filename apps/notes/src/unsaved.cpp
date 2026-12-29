#include "unsaved.h"

#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace notes {

  namespace {
    constexpr Logger kLog("notes");
    constexpr std::string_view kExtension = ".note";

    // The notebook a note is in, or was deleted from.
    std::filesystem::path notebookOf(const std::filesystem::path& note) {
      std::filesystem::path notebook = note.parent_path();
      if (!notebook.empty() && *notebook.begin() == desk::notes::kDeletedFolder) {
        notebook = notebook.lexically_relative(desk::notes::kDeletedFolder);
      }
      return notebook == "." ? std::filesystem::path() : notebook;
    }
  } // namespace

  std::filesystem::path unsavedFolder() {
    const std::filesystem::path state = xdg::stateHome();
    return state.empty() ? state : state / "andromeda" / "notes" / "unsaved";
  }

  bool keepUnsaved(const std::filesystem::path& folder, const std::filesystem::path& note, std::string_view text) {
    if (folder.empty()) {
      return false;
    }
    static unsigned count = 0;
    const auto now = std::chrono::system_clock::now().time_since_epoch().count();
    const std::string notebook = notebookOf(note).string();
    return andromeda::writeFileReplacing(
        folder / std::format("{}-{}{}", now, ++count, kExtension), {notebook, std::string_view("\0", 1), text}, 0600, 0700,
        true
    );
  }

  void restoreUnsaved(const std::filesystem::path& folder, desk::notes::Store& store,
                      const std::function<void(const std::filesystem::path& note)>& made) {
    std::error_code error;
    std::vector<std::filesystem::path> kept;
    for (std::filesystem::directory_iterator at(folder, error); !error && at != std::filesystem::directory_iterator();
         at.increment(error)) {
      if (at->path().extension() == kExtension) {
        kept.push_back(at->path());
      }
    }
    std::ranges::sort(kept);
    for (const std::filesystem::path& file : kept) {
      std::ifstream in(file, std::ios::binary);
      const std::string content{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
      const std::size_t split = content.find('\0');
      if (!in || split == std::string::npos) {
        kLog.warn("unsaved text cannot be read: {}", file.string());
        continue;
      }
      const std::string_view whole = content;
      const auto note = store.create(whole.substr(0, split), whole.substr(split + 1));
      if (!note) {
        kLog.warn("unsaved text cannot become a note and stays in {}", file.string());
        continue;
      }
      if (made) {
        made(note->path);
      }
      std::filesystem::remove(file, error);
      if (error) {
        kLog.warn("remove {}: {}", file.string(), error.message());
      }
    }
  }

} // namespace notes
