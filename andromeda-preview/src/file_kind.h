#pragma once

#include <cstdint>
#include <string_view>

namespace preview {

  enum class FileKind : std::uint8_t { Image, Pdf, Text, Video, Audio, Archive, Font, Folder, Office, Other };

  // Picks the renderer for a shared-mime-info content type (docs/search.md §5 renderer table).
  [[nodiscard]] FileKind kindForContentType(std::string_view contentType);

  // A Word file that our own engine opens.
  [[nodiscard]] bool isWordType(std::string_view contentType);
  // A workbook our own engine opens.
  [[nodiscard]] bool isSheetType(std::string_view contentType);

} // namespace preview
