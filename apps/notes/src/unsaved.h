#pragma once

#include "notes/store.h"

#include <filesystem>
#include <functional>
#include <string_view>

// Text that no write took before the process ended, kept for the next start.
namespace notes {

  // `$XDG_STATE_HOME/andromeda/notes/unsaved`; empty without a state folder.
  [[nodiscard]] std::filesystem::path unsavedFolder();

  // One private file per note: its notebook and its whole text.
  [[nodiscard]] bool keepUnsaved(const std::filesystem::path& folder, const std::filesystem::path& note,
                                 std::string_view text);

  // Makes each kept text a note again. Its file goes only once the note exists; `made` runs between the two.
  void restoreUnsaved(const std::filesystem::path& folder, desk::notes::Store& store,
                      const std::function<void(const std::filesystem::path& note)>& made = {});

} // namespace notes
