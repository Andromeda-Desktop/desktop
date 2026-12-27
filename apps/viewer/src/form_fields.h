#pragma once

#include "document_model.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The boxes of a form: what the helper's FieldsReply holds, and the way through them.
namespace viewer {

  struct Field {
    enum class Kind : std::uint32_t { Text = 1, Check, Radio, Choice, List, Button, Signature };
    // Flags, as in andromeda-preview/pdf/src/form.rs.
    static constexpr std::uint32_t kReadOnly = 1;
    static constexpr std::uint32_t kRequired = 1 << 1;
    static constexpr std::uint32_t kLines = 1 << 2;
    static constexpr std::uint32_t kPassword = 1 << 3;
    static constexpr std::uint32_t kCells = 1 << 4;
    static constexpr std::uint32_t kTyped = 1 << 5; // a choice that also takes words of one's own
    static constexpr std::uint32_t kMany = 1 << 6;
    static constexpr std::uint32_t kComputed = 1 << 7; // worked out from other boxes

    RectF box;          // points, origin top left of the page
    float size = 0.0F;  // of the letters; 0: as large as fits
    std::uint32_t id = 0;
    std::uint32_t group = 0; // the buttons of one question share it
    std::size_t page = 0;
    Kind kind = Kind::Text;
    std::uint32_t flags = 0;
    std::uint32_t rgb = 0;
    std::uint32_t align = 0; // 0 left, 1 center, 2 right
    bool bold = false;
    std::uint32_t longest = 0; // letters; 0: any number
    std::string value;         // not empty: a box that is on; several picked options one to a line
    std::string label;
    std::vector<std::string> options;
    std::string family; // of this computer, nearest to its font

    [[nodiscard]] bool has(std::uint32_t flag) const noexcept { return (flags & flag) != 0; }
    // A person fills it in.
    [[nodiscard]] bool open() const noexcept { return !has(kReadOnly | kComputed) && kind != Kind::Button; }
    [[nodiscard]] bool button() const noexcept { return kind == Kind::Check || kind == Kind::Radio; }
    // Ids from here on are places of a page that wait to be filled in: they become fields when they are.
    static constexpr std::uint32_t kPlace = 1U << 24; // andromeda-preview/pdf/src/making.rs NEW
    [[nodiscard]] bool place() const noexcept { return id >= kPlace; }
  };

  // A field to make, or what one that is there becomes.
  struct Making {
    enum class Edge : std::uint32_t { None, Line, Open }; // Open: a line round it where the page has none
    RectF box;            // points of the file
    std::uint32_t id = 0; // 0: a new one
    std::size_t page = 0;
    Field::Kind kind = Field::Kind::Text;
    std::uint32_t flags = 0;
    std::uint32_t longest = 0;
    std::uint32_t group = 0;
    Edge edge = Edge::None;
    std::string label;
    std::vector<std::string> options;
    std::optional<std::string> value; // unset: as it is
  };
  // The body of FieldsMake.
  [[nodiscard]] std::vector<std::uint8_t> makingBytes(std::span<const Making> all);
  // `field` as it is, its box in points of the file.
  [[nodiscard]] Making makingOf(const Field& field, const RectF& box);

  // Page by page, row by row, each from the left.
  void sortAsRead(std::vector<Field>& fields);

  // Empty when the bytes are not `count` whole records.
  [[nodiscard]] std::vector<Field> readFields(std::span<const std::uint8_t> bytes, std::size_t count);

  // The open box at the point, the smallest of several; a small one is taken from a little beside it.
  [[nodiscard]] const Field* fieldAt(const std::vector<Field>& fields, std::size_t page, float x, float y);

  // Is a signature on this box? The form does not know.
  using Signed = std::function<bool(const Field&)>;
  // The questions of a form and how many have an answer. Boxes to tick are no questions: an empty one is an answer too.
  struct Filled {
    std::size_t done = 0;
    std::size_t all = 0;
    bool operator==(const Filled&) const = default;
  };
  [[nodiscard]] Filled countFilled(const std::vector<Field>& fields, const Signed& isSigned);
  // The next question without an answer after the box `after` (0: from the start), round from the end.
  [[nodiscard]] const Field* nextEmpty(const std::vector<Field>& fields, std::uint32_t after, const Signed& isSigned);
  // The box Tab goes to from the box `from`; null past the ends.
  [[nodiscard]] const Field* nextField(const std::vector<Field>& fields, std::uint32_t from, bool forward);

} // namespace viewer
