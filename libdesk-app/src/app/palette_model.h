#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The command palette's rows and its fuzzy ranking. No UI.
namespace desk::palette {

  enum class Kind : std::uint8_t { Session, Action, Theme };

  struct Item {
    Kind kind = Kind::Action;
    std::string id; // stable across opens: "session:<id>", "action:<name>", "theme:<id>"
    std::string label;
    std::string sub;                       // a session's status or folder; matched after the label
    std::string trailing;                  // "this pane", "window 2", "current"; shown when the
                                           // row has no keys
    std::vector<std::string> keys;         // keycap texts of the bound chord
    std::string off;                       // why the row cannot run now; empty: it can
    std::string glyph;                     // symbol name; a theme row shows its swatch instead
    bool danger = false;                   // the symbol in danger_text (a failed command)
    std::array<std::uint32_t, 3> swatch{}; // a theme's surface, accent and one ANSI colour, 0xRRGGBBAA
    bool subAtEnd = false;                 // the sub sits at the row's end, in place of the trailing text
    std::string terms;                     // matched after the sub, never shown
  };

  struct Fuzzy {
    float score = 0.0F;
    std::vector<std::uint32_t> hits; // codepoint indexes of the matched letters
  };

  struct Match {
    std::size_t item = 0;
    float score = 0.0F;
    std::vector<std::uint32_t> hits;    // in the label
    std::vector<std::uint32_t> subHits; // in the sub, when the label did not match
    int tier = 0;                       // 0: label or inline sub, 1: a sub at the row's end, 2: terms
  };

  // Subsequence match, case-blind for ASCII; spaces in the query are ignored.
  // Consecutive letters and word starts score higher, a later first letter a
  // little lower. nullopt: no match.
  [[nodiscard]] std::optional<Fuzzy> fuzzy(std::string_view query, std::string_view text);

  // Usable rows first, then rows that cannot run; each group by tier, then by
  // score, best first, ties in item order: an empty query lists all. With
  // `themePrefix` a query that starts with "theme" lists only themes and matches
  // the rest of it.
  [[nodiscard]] std::vector<Match> rank(std::string_view query, std::span<const Item> items, bool themePrefix = true);

} // namespace desk::palette
