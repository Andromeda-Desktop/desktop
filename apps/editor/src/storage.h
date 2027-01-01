#pragma once

#include "ui/text/document.h"

#include <expected>
#include <filesystem>
#include <optional>
#include <vector>
#include <functional>
#include <utility>

namespace editor {
  using Path = std::filesystem::path;
  using desk::text::Selection;
  using desk::text::Snapshot;
  inline constexpr std::uintmax_t kEditableBytes = 100'000'000;
  inline constexpr std::uintmax_t kChunkBytes = 10'000'000;

  struct Version {
    std::string tag;
    std::uintmax_t bytes = 0;
    std::string identity;
    std::string digest;
    bool operator==(const Version&) const = default;
  };

  enum class Failure { Missing, Changed, Denied, Invalid, IO, Retained };
  template<class T> using Result = std::expected<T, Failure>;

  enum class Encoding { Utf8, Utf16LE, Utf16BE };

  struct Loaded {
    Version version;
    std::string text;
    std::uintmax_t offset = 0;
    std::size_t cursor = 0;
    bool readOnly = false, bom = false;
    std::string ending = "LF";
    Encoding encoding = Encoding::Utf8;
    [[nodiscard]] bool large() const { return version.bytes > kEditableBytes; }
  };

  struct Draft {
    Path path;
    Version original;
    Selection selection;
    Snapshot text;
    bool bom = false;
    std::string ending = "LF";
    std::uint64_t sequence = 0;
    bool split = false, secondary = false;
    Selection other;
    Encoding encoding = Encoding::Utf8;
  };

  [[nodiscard]] Result<Version> version(const Path& path, bool follow = true);
  // version() without reading the content: its digest is empty.
  [[nodiscard]] Result<Version> peek(const Path& path);
  [[nodiscard]] Result<Loaded> load(const Path& path, std::uintmax_t chunk = 0,
                                    std::optional<std::uintmax_t> byte = {});
  [[nodiscard]] Result<Version> publish(const Path& path, const Path& staging, const Version& staged,
                                        const std::optional<Version>& expected);
  [[nodiscard]] Result<Version> save(const Path& path, const Draft& draft, std::optional<Version> expected,
                                     Path* retained = nullptr);
  [[nodiscard]] Result<Version> saveAs(const Path& path, const Draft& draft, Path* retained = nullptr);
  [[nodiscard]] Path draftPath(const Path& directory);
  [[nodiscard]] bool checkpoint(const Path& path, const Draft& draft);
  [[nodiscard]] Result<Draft> recover(const Path& path);
  [[nodiscard]] std::vector<Path> drafts(const Path& directory);
}
