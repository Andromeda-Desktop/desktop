#pragma once

// Translation catalogs shared by andromeda-ui (i18n::Service) and the compositor: JSON files whose string leaves become
// dotted keys, and "{name}" interpolation.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace i18n {

  // Dotted keys and their texts, in one block with an index of 8 bytes an entry: a catalog has thousands of short ones,
  // and as map nodes they take twice their own size. Views stay valid until the next merge() or clear().
  class Catalog {
  public:
    using Entry = std::pair<std::string, std::string>;

    [[nodiscard]] std::optional<std::string_view> find(std::string_view key) const;
    [[nodiscard]] bool contains(std::string_view key) const { return find(key).has_value(); }
    // The key of an entry with exactly this text. Reads the whole catalog.
    [[nodiscard]] std::optional<std::string_view> keyOf(std::string_view text) const;
    // An entry replaces the one with its key, also one before it in `entries`.
    void merge(const std::vector<Entry>& entries);
    void clear();

  private:
    struct Slot {
      std::uint32_t hash = 0;
      std::uint32_t at = 0; // in m_texts: both lengths, the key, the text
    };
    struct View {
      std::string_view key;
      std::string_view text;
    };
    [[nodiscard]] View read(Slot slot) const;

    std::vector<Slot> m_slots; // by hash
    std::vector<char> m_texts;
  };

  enum class CatalogRead { Ok, Missing, Invalid };

  // Merges the string leaves of the JSON object in `path` into `out` as dotted keys, each after "<prefix>." when a
  // prefix is given. On Invalid, `error` (when given) says why.
  CatalogRead readCatalogFile(const std::filesystem::path& path, Catalog& out, std::string_view prefix = {},
                              std::string* error = nullptr);

  // A module's catalog directory: `sourceDir` when it holds en.json (an uninstalled build), else `installedDir`.
  [[nodiscard]] std::filesystem::path catalogDir(const std::filesystem::path& sourceDir,
                                                 const std::filesystem::path& installedDir);

  namespace detail {
    using Pair = std::pair<std::string_view, std::string>;
    // Replaces each "{name}" with its value; names without a value stay as "{name}" so mismatches show.
    std::string interpolate(std::string_view tmpl, std::span<const Pair> args);
  } // namespace detail

} // namespace i18n
