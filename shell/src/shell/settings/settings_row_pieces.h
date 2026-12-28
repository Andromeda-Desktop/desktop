#pragma once

#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_registry.h"

#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class Flex;
class Renderer;

namespace settings {

  class SettingsControlFactory;

  // SVG shapes over the wallpaper, in units of 80 by 50: a choice as the desktop would look with it.
  struct Miniature {
    Renderer* renderer = nullptr;
    std::string wallpaper; // empty for none

    [[nodiscard]] std::unique_ptr<Node> draw(float width, std::function<std::string()> body) const;
  };

  // The parts of a page that open in place, one at a time. The window clears `open` on leaving.
  struct OpenPart {
    std::string* open = nullptr;
    // A search result's row, which may stand in a closed part.
    std::string highlight;
    // Draws the page again and lets the search result go, so that its part can be closed.
    std::function<void()> rebuild;
  };

  // The symbol a row or link row starts with, where its drawing has one.
  void lead(Flex& row, std::string_view glyph, float scale);
  // The same with a picture of the caller's, an app's icon.
  void lead(Flex& row, std::unique_ptr<Node> picture, float scale);

  // Draws a page's registry rows as its pieces: which row a piece stands for, what it writes, and the light on the one
  // a search result opened.
  class RowPieces {
  public:
    // `rows` are the page's, those that show now.
    RowPieces(SettingsControlFactory& factory, std::vector<const SettingEntry*> rows);

    [[nodiscard]] float scale() const { return m_scale; }
    [[nodiscard]] SettingsControlFactory& factory() const { return m_factory; }
    // By settingRowKey; the first of `keys` the page has, or null.
    [[nodiscard]] const SettingEntry* row(std::initializer_list<std::string_view> keys) const;
    [[nodiscard]] const SettingEntry* row(std::string_view key) const { return row({key}); }

    // A piece stands for its rows: a search result lights it up, and a link to a section scrolls to its first one.
    void add(Flex& group, std::unique_ptr<Flex> piece, const std::vector<const SettingEntry*>& rows = {}) const;
    // The row's name and control in one line; nothing for a row the page has not.
    void line(Flex& group, const SettingEntry* row, std::string title, std::string_view glyph = {}) const;
    // A slider or stepper row under its name, between what its ends mean; `most` shortens a long range.
    void amount(
        Flex& group, const SettingEntry* row, std::string title, std::unique_ptr<Node> low = nullptr,
        std::unique_ptr<Node> high = nullptr, pieces::Room room = pieces::Room::Tight, double most = 0.0
    ) const;

    // That slider alone, for a piece of another shape.
    [[nodiscard]] pieces::Amount slider(const SettingEntry& row, std::string name, double most = 0.0) const;

    // What picking an option of a select row, or resting its slider at a value, writes.
    [[nodiscard]] std::function<void(std::string value)> choose(const SettingEntry& row) const;
    [[nodiscard]] std::function<void(double value)> set(const SettingEntry& row) const;

    using Draw = std::function<std::unique_ptr<Node>(const std::string& value, float width)>;
    using Name = std::function<std::string(const SelectOption& option)>;
    // The options of a select row as pictures, those of `order` first. `draw` outlives this object: a narrower window
    // draws them again. `width` and `columns` as in pieces::pictures.
    [[nodiscard]] std::unique_ptr<Flex> pictures(
        const SettingEntry& row, std::initializer_list<std::string_view> order, Draw draw, Name name = {},
        float width = pieces::kChoiceWidth, std::size_t columns = 0
    ) const;

    // Whether the part named `key` shows: it does while open, and for a search result among `rows`.
    [[nodiscard]] bool opened(
        const OpenPart& parts, std::string_view key, std::initializer_list<const SettingEntry*> rows
    ) const;
    // "More" or "Fewer" for a group's name line, over the part `key`; `name` is what a screen reader calls it.
    [[nodiscard]] std::unique_ptr<Node> more(const OpenPart& parts, std::string_view key, std::string name) const;
    // A row that opens its part under it; nothing when the page has none of `rows`.
    void part(
        Flex& card, const OpenPart& parts, std::string_view key, std::string title, std::string value,
        std::initializer_list<const SettingEntry*> rows, const std::function<void(Flex&)>& fill,
        std::string_view glyph = {}
    ) const;
    // A card's row with a slider at its end.
    [[nodiscard]] std::unique_ptr<Flex> sliderRow(std::string title, pieces::Amount amount) const;
    // A card's row: the name, and at the end the control the registry row asks for.
    void control(Flex& card, const SettingEntry* row, std::string title) const;
    // A select row of a card as words side by side, those of `order` first; nothing for a row the page has not.
    void words(
        Flex& card, const SettingEntry* row, std::string title, std::initializer_list<std::string_view> order = {},
        const Name& word = {}
    ) const;

    // The section's rows that only press something, with what that does under their name.
    void buttons(Flex& group, SettingsSection section) const;

    // The options of a row that takes several, each a small button that is on or off.
    [[nodiscard]] std::unique_ptr<Flex> several(const SettingEntry& row) const;

  private:
    // On a screen with a bar of its own: an arrow on what differs there, which makes it follow the bar again.
    void addFollowButton(Flex& piece, const std::vector<const SettingEntry*>& rows) const;

    SettingsControlFactory& m_factory;
    std::vector<const SettingEntry*> m_rows;
    float m_scale;
    mutable bool m_sectionShown = false;
  };

} // namespace settings
