#pragma once

#include "notes/note.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The links of a note's text and what their targets name. Folders are those of notes, relative to the Notes folder.
namespace desk::notes {

  struct Link {
    enum class Kind : std::uint8_t {
      Words,      // `[words](target)`
      Picture,    // `![words](target)`
      Definition, // `[label]: target`
      Address,    // a bare web or mail address
    };
    Kind kind = Kind::Words;
    Range whole; // byte offsets into the line
    Range words;
    Range target; // without `<>`
    bool operator==(const Link&) const = default;
  };

  // Past the code span that opens at `at`, or past its backticks alone when nothing closes them.
  [[nodiscard]] std::size_t pastCode(std::string_view line, std::size_t at);

  // The links of one line outside code spans, by where they start; one inside another's words follows it.
  [[nodiscard]] std::vector<Link> links(std::string_view line);

  // An http, https or mailto address.
  [[nodiscard]] bool webAddress(std::string_view target);

  // The path a target names, percent-decoded and without its fragment; nullopt for an address with a scheme and for a
  // target that is a fragment or a query alone.
  [[nodiscard]] std::optional<std::filesystem::path> targetPath(std::string_view target);

  // `text`, a whole note, with the relative targets outside code naming the same files from the folder `to` as they did
  // from `from`. A target written the shortest way comes back byte for byte when the note moves back.
  [[nodiscard]] std::string rebaseTargets(std::string_view text, const std::filesystem::path& from,
                                          const std::filesystem::path& to);

} // namespace desk::notes
