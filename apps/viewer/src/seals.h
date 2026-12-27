#pragma once

#include "document_model.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Seals: signatures made with a certificate, as the helper reads them from a document.
namespace viewer {

  struct SealChange {
    enum class Kind : std::uint32_t { Page = 1, Pages, Removed, Other, Filled, Marked, Sealed };
    Kind kind = Kind::Other;
    std::optional<std::size_t> page;
    std::string field;
    bool operator==(const SealChange&) const = default;
  };

  struct Seal {
    enum class State : std::uint32_t { Sound, Broken, Unreadable, Outdated };
    enum class Trust : std::uint32_t { None, Vouched, Own };
    using Print = std::array<std::uint8_t, 32>;

    State state = State::Unreadable;
    Trust trust = Trust::None;
    bool valid = false;    // the certificate was in force
    bool stamped = false;  // a time service vouches for `made`
    bool altered = false;  // more than what people do to a sealed file
    bool timeOnly = false; // nobody's name, only a time
    std::optional<std::size_t> page;
    RectF box;
    std::int64_t made = 0; // seconds since 1970, 0 for unknown
    std::int64_t until = 0;
    Print print{}; // of the certificate
    std::string name;
    std::string company;
    std::string issuer;
    std::string reason;
    std::vector<SealChange> changes;
  };

  // Empty when the bytes are not `count` whole records.
  [[nodiscard]] std::vector<Seal> readSeals(std::span<const std::uint8_t> bytes, std::size_t count);

  // How a document stands with its seals, the worst one first.
  enum class Sealed : std::uint8_t {
    None,
    Holds,     // nothing changed since the last one
    Added,     // only what people do to a sealed file: a field, a note
    Unclear,   // it cannot be checked
    Altered,   // the pages or what they show changed after it
    Broken,
  };
  [[nodiscard]] Sealed standing(const std::vector<Seal>& seals);

  // The body of SealLook.
  struct SealLook {
    std::uint32_t field = 0;
    std::optional<std::size_t> page; // without a field: where it shows, if it does
    RectF box;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> pixels; // as annot::stampBody takes them
    bool alone = false; // the line alone: a signature is there already
    std::string name;
    std::string line;
    std::string reason;
  };
  [[nodiscard]] std::vector<std::uint8_t> sealBody(const SealLook& look);

} // namespace viewer
