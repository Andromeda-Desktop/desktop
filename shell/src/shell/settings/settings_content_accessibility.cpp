#include "shell/settings/settings_content_accessibility.h"

#include "render/scene/accessible.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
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

    // A card's rows in their order.
    struct Place {
      std::string_view key;        // after kInput where it starts with a dot
      std::string_view label = {}; // the page's own word, else the row's title
      std::string_view needs = {}; // the switch without which it has nothing to change
      bool plain = false;          // the label alone says what it does
      std::string_view low = {};   // what the ends of a slider mean
      std::string_view high = {};
      double most = 0.0; // shortens a slider's range
    };

    constexpr std::string_view kCaptions = "accessibility.live_captions";
    constexpr std::string_view kScreenKeys = "on_screen_keyboard.enabled";
    constexpr auto kZoom = std::to_array<Place>({
        {.key = ".zoom", .label = "zoom", .plain = true},
        {.key = ".zoom_style", .label = "zoom-shows", .needs = ".zoom", .plain = true},
        {.key = ".zoom_level", .label = "how-much", .needs = ".zoom", .plain = true, .low = "small", .high = "large",
         .most = 8.0},
    });
    constexpr auto kZoomMore = std::to_array<Place>({
        {.key = ".large_text", .label = "large-text"},
        {.key = ".zoom_pointer", .label = "zoom-pointer", .needs = ".zoom", .plain = true},
        {.key = ".zoom_follow_caret", .label = "zoom-caret", .needs = ".zoom", .plain = true},
        {.key = ".zoom_follow_focus", .label = "zoom-focus", .needs = ".zoom", .plain = true},
    });
    constexpr auto kHear = std::to_array<Place>({
        {.key = "accessibility.mono_audio", .label = "mono"},
        {.key = "accessibility.flash_screen_on_alerts", .label = "flash", .plain = true},
        {.key = kCaptions, .label = "captions"},
        {.key = "accessibility.captions_source", .label = "captions-source", .needs = kCaptions, .plain = true},
        {.key = "accessibility.captions_size", .label = "captions-size", .needs = kCaptions, .plain = true},
        {.key = "accessibility.captions_in_screenshots", .label = "captions-shots", .needs = kCaptions, .plain = true},
    });
    constexpr auto kType = std::to_array<Place>({
        {.key = ".sticky_keys", .label = "sticky"},
        {.key = ".slow_keys", .label = "slow-keys"},
        {.key = ".bounce_keys", .label = "bounce"},
        {.key = ".accessibility_shortcuts", .label = "shift"},
        {.key = kScreenKeys, .label = "screen-keys"},
        {.key = "on_screen_keyboard.open", .label = "screen-keys-open", .needs = kScreenKeys, .plain = true},
        {.key = "on_screen_keyboard.design", .label = "screen-keys-size", .needs = kScreenKeys, .plain = true},
        {.key = "on_screen_keyboard.look", .label = "screen-keys-look", .needs = kScreenKeys, .plain = true},
        {.key = "widget.on_screen_keyboard.show", .needs = kScreenKeys, .plain = true},
    });
    constexpr auto kPoint = std::to_array<Place>({
        {.key = ".hover_click", .label = "hover"},
        {.key = ".hover_click_delay", .label = "how-long", .needs = ".hover_click", .plain = true},
        {.key = ".mouse_keys", .label = "mouse-keys"},
        {.key = ".mouse_keys_speed", .label = "pointer-speed", .needs = ".mouse_keys", .plain = true, .low = "slow",
         .high = "fast"},
    });
    constexpr auto kSpeak = std::to_array<Place>({
        {.key = "accessibility.read_voice", .label = "voice"},
        {.key = "accessibility.read_rate", .label = "voice-speed", .plain = true, .low = "slow", .high = "fast"},
        {.key = "accessibility.dictation_language", .label = "dictation"},
    });

    // The five needs the page opens by; each shows its own cards.
    struct Door {
      std::string_view id;
      std::string_view glyph;
      std::span<const Place> places;
      std::array<std::string_view, 2> sections; // whose other rows follow
      std::array<std::string_view, 2> models;   // the downloads it shows
    };
    constexpr std::array<Door, 5> kDoors{{
        {"see", "eye", {}, {"zoom"}, {}},
        {"hear", "volume", kHear, {"live-captions"}, {"speech-languages"}},
        {"type", "keyboard", kType, {"keyboard-help"}, {}},
        {"point", "mouse", kPoint, {"hover-click"}, {}},
        {"speak", "microphone", kSpeak, {"read-aloud", "voice-typing"}, {"speech-voices", "speech-languages"}},
    }};

    std::string fullKey(std::string_view key) {
      return key.starts_with('.') ? std::string(kInput) + std::string(key.substr(1)) : std::string(key);
    }

    bool isOn(const SettingEntry* row) {
      const auto* toggle = row != nullptr ? std::get_if<ToggleSetting>(&row->control) : nullptr;
      return toggle != nullptr && toggle->checked;
    }

    bool isModels(const SettingEntry& row) { return row.group == "speech-voices" || row.group == "speech-languages"; }

    // One row of a card: the name, what it does under it where the name says little, and its control at the end.
    void addRow(Flex& card, const RowPieces& page, const SettingEntry& row, const Place& place = {}, std::string title = {}) {
      if (title.empty()) {
        title = place.label.empty() ? row.title : text(place.label);
      }
      const float scale = page.scale();
      if (std::holds_alternative<SliderSetting>(row.control)) {
        pieces::Amount slider = page.slider(row, title, place.most);
        if (!place.low.empty()) {
          slider.low = pieces::amountWord(text(place.low), scale);
          slider.high = pieces::amountWord(text(place.high), scale);
        }
        page.add(card, page.sliderRow(std::move(title), std::move(slider)), {&row});
        return;
      }
      auto control = page.factory().makeEntryControl(row);
      if (control == nullptr) {
        return; // a row that only opens another page: its settings are here
      }
      if (row.aside && isOn(&row)) {
        auto first = page.factory().makeSelect(row.aside->select, row.aside->path);
        // The menu keeps to its words, so that the name finds room beside it.
        if (auto* menu = dynamic_cast<Select*>(first.get()); menu != nullptr) {
          menu->setPlain();
        }
        auto both = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
        both->addChild(std::move(first));
        both->addChild(std::move(control));
        control = std::move(both);
      }
      page.add(
          card, group::row(std::move(title), std::move(control), scale, place.plain ? std::string{} : row.subtitle),
          {&row}
      );
    }

    // All five sizes, by the names Keyboard and mouse gives them.
    void addPointerSize(Flex& card, const SettingsAccessibilityContext& ctx, float scale) {
      static constexpr std::array<std::string_view, 5> kSizes{"24", "32", "48", "64", "96"};
      if (ctx.pointerSize.empty() || !ctx.setPointerSize) {
        return;
      }
      std::vector<ui::SegmentedOption> options;
      for (const std::string_view size : kSizes) {
        options.push_back({.label = i18n::tr("settings.input.pointer.size-" + std::string(size))});
      }
      const auto at = std::ranges::find(kSizes, std::string_view(ctx.pointerSize));
      card.addChild(group::row(
          text("pointer-size"),
          ui::segmented({
              .options = std::move(options),
              // A size from the config file marks none of them.
              .selectedIndex = at != kSizes.end() ? static_cast<std::size_t>(at - kSizes.begin()) : kSizes.size(),
              .scale = scale,
              .onChange = [set = ctx.setPointerSize](std::size_t index) { set(std::string(kSizes[index])); },
          }),
          scale, text("pointer-also")
      ));
    }

    // The door of a row a search or a link leads to, so that it stands open.
    std::string_view doorOf(std::string_view highlight, const std::vector<const SettingEntry*>& rows) {
      if (highlight.ends_with(".read-aloud") || highlight.ends_with(".voice-typing")) {
        return "speak";
      }
      if (highlight.ends_with(".live-captions")) {
        return "hear";
      }
      const auto row = std::ranges::find_if(rows, [highlight](const SettingEntry* entry) {
        return settingEntryKey(*entry) == highlight;
      });
      if (row == rows.end()) {
        return {};
      }
      const std::string_view section = settingsSectionId((*row)->section);
      for (const Door& door : kDoors) {
        const bool named = std::ranges::any_of(door.places, [&](const Place& place) {
          return fullKey(place.key) == settingRowKey(**row);
        });
        if (named || (isModels(**row) ? std::ranges::contains(door.models, (*row)->group)
                                      : std::ranges::contains(door.sections, section))) {
          return door.id;
        }
      }
      return "see";
    }

    void addDoors(Flex& content, std::string_view chosen, const SettingsAccessibilityContext& ctx, float scale) {
      const float gap = Tokens::spaceP8;
      const float wide = (metrics::liveContentWidth() - 4.0F * gap) / static_cast<float>(kDoors.size());
      auto doors = ui::row({.align = FlexAlign::Stretch, .gap = gap * scale, .fillWidth = true});
      for (const Door& door : kDoors) {
        const bool open = chosen == door.id;
        const std::string name = text(door.id);
        const float radius = Style::scaledRadius(Tokens::radiusR12, scale);
        doors->addChild(
            ui::button({
                .variant = ButtonVariant::Secondary,
                .padding = Tokens::spaceP12 * scale,
                .radius = radius,
                .onClick = [state = ctx.door, id = std::string(door.id), rebuild = ctx.parts.rebuild] {
                  *state = id;
                  rebuild();
                },
                .configure =
                    [&](Button& tile) {
                      tile.setDirection(FlexDirection::Vertical);
                      tile.setAlign(FlexAlign::Center);
                      // From the top, so the symbols and names line up whatever a door's words take.
                      tile.setContentAlign(ButtonContentAlign::Start);
                      tile.setGap(Tokens::spaceP4 * scale);
                      tile.setMinWidth(wide * scale);
                      tile.addChild(page_rows::symbol(door.glyph, Tokens::spaceP24 * scale, ColorRole::Label1));
                      tile.addChild(page_rows::title(name, scale));
                      tile.addChild(ui::label({
                          .text = text(std::string(door.id) + "-why"),
                          .fontSize = Style::fontSizeCaption * scale,
                          .color = colorSpecFromRole(ColorRole::Label2),
                          .maxWidth = (wide - 2.0F * Tokens::spaceP8) * scale,
                          .maxLines = 2,
                          .textAlign = TextAlign::Center,
                      }));
                      tile.setAccessible(
                          {.role = AccessibleRole::RadioButton, .name = name, .checked = open, .actionName = "press"}
                      );
                      tile.setCheckBadge(open, scale, radius, /*badge=*/false, colorSpecFromRole(ColorRole::Accent));
                    },
            })
        );
      }
      content.addChild(std::move(doors));
    }

  } // namespace

  void addSettingsAccessibility(Flex& content, const SettingsAccessibilityContext& ctx) {
    auto rows = ctx.rows;
    if (ctx.textSize != nullptr) {
      rows.push_back(ctx.textSize);
    }
    const RowPieces page(*ctx.factory, rows);
    const float scale = page.scale();
    if (const std::string_view found = doorOf(ctx.parts.highlight, rows); !found.empty()) {
      *ctx.door = found;
    }
    const auto at = std::ranges::find(kDoors, std::string_view(*ctx.door), &Door::id);
    const Door& door = at != kDoors.end() ? *at : kDoors.front();
    addDoors(content, door.id, ctx, scale);

    // Every row some place names, so that the rows nothing names still show.
    std::vector<const SettingEntry*> shown;
    const auto name = [&](std::span<const Place> places) {
      for (const Place& place : places) {
        shown.push_back(page.row(fullKey(place.key)));
      }
    };
    name(kZoom);
    name(kZoomMore);
    for (const Door& each : kDoors) {
      name(each.places);
    }
    const auto place = [&](Flex& card, std::span<const Place> places) {
      for (const Place& each : places) {
        const SettingEntry* row = page.row(fullKey(each.key));
        if (row != nullptr && (each.needs.empty() || isOn(page.row(fullKey(each.needs))))) {
          addRow(card, page, *row, each);
        }
      }
    };
    const auto close = [&](std::string_view heading, std::unique_ptr<Flex> card) {
      if (!group::hasRows(*card)) {
        return;
      }
      group::rule(*card, scale);
      content.addChild(pieces::heading(text(heading), scale));
      content.addChild(std::move(card));
    };

    const bool see = door.id == "see";
    auto card = group::card(scale);
    if (see) {
      const auto letter = [scale](float size) {
        return ui::label({
            .text = "A",
            .fontSize = size * scale,
            .fontWeight = FontWeight::Medium,
            .color = colorSpecFromRole(ColorRole::Label2),
        });
      };
      if (const SettingEntry* size = page.row("accessibility.text_scale"); size != nullptr) {
        pieces::Amount amount = page.slider(*size, text("text-size"));
        amount.low = letter(Style::fontSizeCaption);
        amount.high = letter(Tokens::sizeSymbolL);
        page.add(*card, page.sliderRow(text("text-size"), std::move(amount)), {size});
      }
      addPointerSize(*card, ctx, scale);
      const SettingEntry* contrast = page.row("andromeda.appearance.increase_contrast");
      const SettingEntry* plainContrast = page.row("accessibility.high_contrast");
      page.control(*card, contrast != nullptr ? contrast : plainContrast, text("contrast"));
      page.control(*card, page.row("andromeda.appearance.reduce_transparency"), text("solid"));
      page.control(*card, page.row("andromeda.appearance.reduce_motion"), text("still"));
      page.control(*card, page.row(fullKey(".screen_reader")), text("screen-reader"));
    } else {
      place(*card, door.places);
    }
    shown.push_back(page.row(fullKey(".screen_reader")));
    shown.push_back(page.row("accessibility.text_scale"));
    shown.push_back(page.row("accessibility.high_contrast"));
    shown.push_back(page.row("andromeda.appearance.increase_contrast"));
    shown.push_back(page.row("andromeda.appearance.reduce_transparency"));
    shown.push_back(page.row("andromeda.appearance.reduce_motion"));
    for (const SettingEntry* row : ctx.rows) {
      if (!std::ranges::contains(shown, row) && !isModels(*row)
          && std::ranges::contains(door.sections, settingsSectionId(row->section))) {
        addRow(*card, page, *row);
      }
    }
    close(door.id, std::move(card));

    if (see) {
      auto zoom = group::card(scale);
      place(*zoom, kZoom);
      if (group::hasRows(*zoom)) {
        const bool more = page.opened(ctx.parts, "zoom-more", {page.row(fullKey(".large_text"))});
        if (more) {
          place(*zoom, kZoomMore);
        }
        group::rule(*zoom, scale);
        content.addChild(pieces::heading(
            text("zoom"), scale, page.more(ctx.parts, "zoom-more", text("zoom"))
        ));
        content.addChild(std::move(zoom));
      }
    }

    // Each model says how large it is; the row that asks for the list again says only that.
    auto downloads = group::card(scale);
    for (const SettingEntry* row : ctx.rows) {
      if (isModels(*row) && std::ranges::contains(door.models, row->group)) {
        const char* named = row->group == "speech-voices" ? "voice-of" : "language-of";
        addRow(
            *downloads, page, *row, {},
            row->subtitle.empty() ? row->title
                                  : i18n::tr("settings.accessibility-page." + std::string(named), "name", row->title)
        );
      }
    }
    if (group::hasRows(*downloads)) {
      close("speech", std::move(downloads));
      content.addChild(pieces::note(i18n::tr("settings.accessibility.languages-footnote"), scale));
    }

    // A row no door knows, from a newer section.
    auto rest = group::card(scale);
    for (const SettingEntry* row : ctx.rows) {
      const std::string_view section = settingsSectionId(row->section);
      const bool housed = std::ranges::any_of(kDoors, [&](const Door& each) {
        return std::ranges::contains(each.sections, section);
      });
      if (!std::ranges::contains(shown, row) && !isModels(*row) && !housed) {
        addRow(*rest, page, *row);
      }
    }
    close("more", std::move(rest));
  }

} // namespace settings
