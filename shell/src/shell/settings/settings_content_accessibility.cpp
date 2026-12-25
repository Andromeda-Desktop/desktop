#include "shell/settings/settings_content_accessibility.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/controls/select.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <span>
#include <string_view>
#include <utility>
#include <variant>

namespace settings {
  namespace {

    std::string text(std::string_view key) { return i18n::tr("settings.accessibility-page." + std::string(key)); }

    constexpr std::string_view kInput = "andromeda.input.accessibility.";

    // A group's rows in their order.
    struct Place {
      std::string_view key;         // after kInput where it starts with a dot
      std::string_view label = {};  // the page's own word, else the row's title
      std::string_view needs = {};  // the switch without which it has nothing to change
      bool plain = false;           // the label alone says what it does
      std::string_view amount = {}; // on, this row stands in the same piece: how long, how fast, how large
      std::string_view low = {};    // what the ends of that amount, or of its own slider, mean
      std::string_view high = {};
      double most = 0.0; // shortens its range
    };
    struct Group {
      std::string_view id;
      std::span<const Place> places;
      std::array<std::string_view, 2> sections; // whose other rows follow
    };

    constexpr std::string_view kCaptions = "accessibility.live_captions";
    constexpr auto kSee = std::to_array<Place>({
        {.key = ".zoom", .label = "zoom", .amount = ".zoom_level", .low = "small", .high = "large", .most = 8.0},
        {.key = ".zoom_style", .label = "zoom-shows", .needs = ".zoom", .plain = true},
        {.key = ".zoom_pointer", .label = "zoom-pointer", .needs = ".zoom", .plain = true},
        {.key = ".zoom_follow_caret", .label = "zoom-caret", .needs = ".zoom", .plain = true},
        {.key = ".zoom_follow_focus", .label = "zoom-focus", .needs = ".zoom", .plain = true},
        {.key = ".large_text", .label = "large-text"},
        {.key = ".screen_reader", .label = "screen-reader"},
        {.key = "accessibility.read_voice", .label = "voice"},
        {.key = "accessibility.read_rate", .label = "voice-speed", .low = "slow", .high = "fast"},
    });
    constexpr auto kHear = std::to_array<Place>({
        {.key = "accessibility.mono_audio", .label = "mono"},
        {.key = "accessibility.flash_screen_on_alerts", .label = "flash"},
        {.key = kCaptions, .label = "captions"},
        {.key = "accessibility.captions_source", .label = "captions-source", .needs = kCaptions},
        {.key = "accessibility.captions_size", .label = "captions-size", .needs = kCaptions},
        {.key = "accessibility.captions_in_screenshots", .label = "captions-shots", .needs = kCaptions},
    });
    constexpr std::string_view kScreenKeys = "on_screen_keyboard.enabled";
    constexpr auto kType = std::to_array<Place>({
        {.key = ".sticky_keys", .label = "sticky"},
        {.key = ".slow_keys", .label = "slow-keys"},
        {.key = ".bounce_keys", .label = "bounce"},
        {.key = ".accessibility_shortcuts", .label = "shift"},
        {.key = kScreenKeys, .label = "screen-keys"},
        {.key = "on_screen_keyboard.design", .label = "screen-keys-size", .needs = kScreenKeys, .plain = true},
        {.key = "on_screen_keyboard.look", .label = "screen-keys-look", .needs = kScreenKeys, .plain = true},
        {.key = "on_screen_keyboard.open", .label = "screen-keys-open", .needs = kScreenKeys, .plain = true},
        {.key = "accessibility.dictation_language", .label = "dictation"},
    });
    constexpr auto kPoint = std::to_array<Place>({
        {.key = ".hover_click", .label = "hover", .amount = ".hover_click_delay"},
        {.key = ".mouse_keys", .label = "mouse-keys", .amount = ".mouse_keys_speed", .low = "slow", .high = "fast"},
    });

    std::string fullKey(std::string_view key) {
      return key.starts_with('.') ? std::string(kInput) + std::string(key.substr(1)) : std::string(key);
    }

    bool isOn(const SettingEntry* row) {
      const auto* toggle = row != nullptr ? std::get_if<ToggleSetting>(&row->control) : nullptr;
      return toggle != nullptr && toggle->checked;
    }

    // The name with its control, and under it what the setting does, since these names say little by themselves. Once
    // it is on, its `amount` takes the place of those words.
    void addRow(Flex& group, const RowPieces& page, const SettingEntry& row, const Place& place = {}, std::string title = {}) {
      if (title.empty()) {
        title = place.label.empty() ? row.title : text(place.label);
      }
      const SettingEntry* amount = place.amount.empty() ? nullptr : page.row(fullKey(place.amount));
      const float scale = page.scale();
      const auto beside = [scale](std::unique_ptr<Node> first, std::unique_ptr<Node> last) {
        auto both = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
        // The menu keeps to its words, so that the name finds room beside it.
        if (auto* menu = dynamic_cast<Select*>(first.get()); menu != nullptr) {
          menu->setPlain();
        }
        both->addChild(std::move(first));
        both->addChild(std::move(last));
        return both;
      };
      if (std::holds_alternative<SliderSetting>(row.control)) {
        if (place.low.empty()) {
          page.amount(group, &row, std::move(title));
        } else {
          page.amount(
              group, &row, std::move(title), pieces::amountWord(text(place.low), scale),
              pieces::amountWord(text(place.high), scale)
          );
        }
        return;
      }
      auto control = page.factory().makeEntryControl(row);
      if (control == nullptr) {
        return; // a row that only opens another page: its settings are here
      }
      if (row.aside && isOn(&row)) {
        control = beside(page.factory().makeSelect(row.aside->select, row.aside->path), std::move(control));
      }
      std::unique_ptr<Node> under;
      if (amount != nullptr && isOn(&row)) {
        if (std::holds_alternative<SliderSetting>(amount->control)) {
          pieces::Amount slider = page.slider(*amount, title, place.most);
          if (!place.low.empty()) {
            slider.low = pieces::amountWord(text(place.low), scale);
            slider.high = pieces::amountWord(text(place.high), scale);
          }
          under = pieces::amount(std::move(slider), scale);
        } else {
          control = beside(page.factory().makeEntryControl(*amount), std::move(control));
        }
      }
      if (under == nullptr && !place.plain && !row.subtitle.empty()) {
        under = pieces::note(row.subtitle, scale);
      }
      auto piece = under == nullptr
          ? pieces::line({}, std::move(title), std::move(control), scale)
          : pieces::titled(std::move(title), std::move(under), scale, pieces::Room::Tight, std::move(control));
      page.add(group, std::move(piece), {&row, amount});
    }

    void addPointerSize(Flex& group, const SettingsAccessibilityContext& ctx, float scale) {
      static constexpr std::array<std::string_view, 5> kSizes{"24", "32", "48", "64", "96"};
      if (ctx.pointerSize.empty() || !ctx.setPointerSize) {
        return;
      }
      const int now = std::atoi(ctx.pointerSize.c_str());
      const auto at =
          std::ranges::find_if(kSizes, [now](std::string_view size) { return std::atoi(size.data()) >= now; });
      const auto place = std::min<std::ptrdiff_t>(at - kSizes.begin(), std::ssize(kSizes) - 1);
      group.addChild(
          pieces::titled(
              text("pointer-size"),
              pieces::amount(
                  {
                      .value = static_cast<double>(place),
                      .min = 0.0,
                      .max = static_cast<double>(kSizes.size() - 1),
                      .step = 1.0,
                      .name = text("pointer-size"),
                      .low = page_rows::symbol("pointer", Tokens::sizeSymbolInline * scale, ColorRole::Label2),
                      .high = page_rows::symbol("pointer", Tokens::sizeSymbolL * scale, ColorRole::Label2),
                      .moved = {},
                      .rest = {},
                      .commit = [set = ctx.setPointerSize](
                                    double value
                                ) { set(std::string(kSizes[static_cast<std::size_t>(std::lround(value))])); },
                  },
                  scale
              ),
              scale, pieces::Room::Tight
          )
      );
    }

  } // namespace

  void addSettingsAccessibility(Flex& content, const SettingsAccessibilityContext& ctx) {
    auto rows = ctx.rows;
    if (ctx.textSize != nullptr) {
      rows.push_back(ctx.textSize);
    }
    const RowPieces page(*ctx.factory, rows);
    const float scale = page.scale();
    std::vector<const SettingEntry*> shown;
    const auto known = [&](std::string_view key) {
      const SettingEntry* row = page.row(key);
      shown.push_back(row);
      return row;
    };

    auto sizes = pieces::pairs(scale);
    const auto letter = [scale](float size) {
      return ui::label({
          .text = "A",
          .fontSize = size * scale,
          .fontWeight = FontWeight::Medium,
          .color = colorSpecFromRole(ColorRole::Label2),
      });
    };
    page.amount(
        *sizes, known("accessibility.text_scale"), text("text-size"), letter(Style::fontSizeCaption),
        letter(Tokens::sizeSymbolL)
    );
    addPointerSize(*sizes, ctx, scale);
    auto look = pieces::thirds(scale);
    const SettingEntry* contrast = known("andromeda.appearance.increase_contrast");
    const SettingEntry* plainContrast = known("accessibility.high_contrast");
    page.line(*look, contrast != nullptr ? contrast : plainContrast, text("contrast"));
    page.line(*look, known("andromeda.appearance.reduce_transparency"), text("solid"));
    page.line(*look, known("andromeda.appearance.reduce_motion"), text("still"));

    // The voices and languages to download serve several groups, so they stand on their own under them.
    std::vector<const SettingEntry*> downloads;
    for (const SettingEntry* row : ctx.rows) {
      if (row->group == "speech-voices" || row->group == "speech-languages") {
        downloads.push_back(row);
        shown.push_back(row);
      }
    }

    const std::array<Group, 4> groups{{
        {"see", kSee, {"zoom", "read-aloud"}},
        {"hear", kHear, {"live-captions"}},
        {"type", kType, {"keyboard-help", "voice-typing"}},
        {"point", kPoint, {"hover-click"}},
    }};
    for (const Group& group : groups) {
      for (const Place& place : group.places) {
        known(fullKey(place.key));
        if (!place.amount.empty()) {
          known(fullKey(place.amount));
        }
      }
    }
    // The rows that no group names, so that none is lost.
    const auto addOthers = [&](Flex& grid, const auto& belongs) {
      for (const SettingEntry* row : ctx.rows) {
        if (!std::ranges::contains(shown, row) && belongs(settingsSectionId(row->section))) {
          addRow(grid, page, *row);
          shown.push_back(row);
        }
      }
    };
    for (const Group& group : groups) {
      auto grid = pieces::pairs(scale);
      for (const Place& place : group.places) {
        const SettingEntry* row = page.row(fullKey(place.key));
        if (row != nullptr && (place.needs.empty() || isOn(page.row(fullKey(place.needs))))) {
          addRow(*grid, page, *row, place);
        }
      }
      addOthers(*grid, [&](std::string_view section) { return std::ranges::contains(group.sections, section); });
      const bool see = group.id == "see";
      if (grid->children().empty() && (!see || (sizes->children().empty() && look->children().empty()))) {
        continue;
      }
      content.addChild(pieces::heading(text(group.id), scale));
      if (see) {
        content.addChild(std::move(sizes));
        content.addChild(std::move(look));
      }
      if (!grid->children().empty()) {
        content.addChild(std::move(grid));
      }
    }
    if (!downloads.empty()) {
      content.addChild(pieces::heading(text("speech"), scale));
      auto grid = pieces::pairs(scale);
      for (const SettingEntry* row : downloads) {
        // Each model says how large it is; the row that asks for the list again says only that.
        const char* named = row->group == "speech-voices" ? "voice-of" : "language-of";
        addRow(
            *grid, page, *row, {},
            row->subtitle.empty() ? row->title
                                  : i18n::tr("settings.accessibility-page." + std::string(named), "name", row->title)
        );
      }
      content.addChild(std::move(grid));
      content.addChild(pieces::note(i18n::tr("settings.accessibility.languages-footnote"), scale));
    }
    auto rest = pieces::pairs(scale);
    addOthers(*rest, [](std::string_view) { return true; });
    if (!rest->children().empty()) {
      content.addChild(pieces::heading(text("more"), scale));
      content.addChild(std::move(rest));
    }
  }

} // namespace settings
