#pragma once

#include "chapters.h"
#include "document_model.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace viewer {

  // Where a link goes: a place in the document or an address.
  struct LinkGoal {
    struct Place {
      std::size_t page = 0;
      float down = -1.0F; // points from the top of the page, less than 0: it does not say
      bool operator==(const Place&) const = default;
    };
    std::variant<Place, std::string> to;
    bool operator==(const LinkGoal&) const = default;
  };

  // A link on a page. One that covers several lines is several, which change together.
  struct PageLink {
    std::uint32_t id = 0;
    RectF area; // in points
    LinkGoal goal;
  };

  namespace links {
    // What the helper sends, `count` of them, and what it takes: `areas` in points of the page in the file, none to change a link.
    [[nodiscard]] std::vector<PageLink> read(std::span<const std::uint8_t> bytes, std::size_t count);
    [[nodiscard]] std::vector<std::uint8_t> bytes(const std::vector<RectF>& areas, const LinkGoal& goal);

    // Whether a click may open it: the web and mail, never a local file or a program. It comes from the file.
    [[nodiscard]] bool opens(std::string_view address);
    // How an address is shown and typed: without the mailto: of an e-mail.
    [[nodiscard]] std::string shown(std::string_view address);
    // The page, web or e-mail address that `text` is; none when it is just words.
    [[nodiscard]] std::optional<std::string> address(std::string_view text);

    struct Offer {
      LinkGoal goal;
      std::string chapter; // its name, for a chapter
      bool meant = false;   // what was typed, or the chapter with just the name of the words
      bool operator==(const Offer&) const = default;
    };
    // What typed text can mean, the likeliest first: a page by its number in any of our digits, an address, chapters.
    // With nothing typed, the chapters that are named in `on`, the words the link is made on, then the first ones.
    [[nodiscard]] std::vector<Offer> offers(std::string_view typed, std::string_view on, std::size_t pages, const Chapters& chapters, std::size_t most);
  } // namespace links

} // namespace viewer
