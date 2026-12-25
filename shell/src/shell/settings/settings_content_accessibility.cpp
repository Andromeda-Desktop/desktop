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

    // A group's rows in their order. `needs` is the switch without which a row has nothing to change.
    struct Place {
      std::string_view key; // after kInput where it starts with a dot
      std::string_view needs = {};
    };
    struct Group {
      std::string_view id;
      std::span<const Place> places;
      std::array<std::string_view, 2> sections; // whose other rows follow
    };

    constexpr auto kSee = std::to_array<Place>({
        {".zoom"},
        {".zoom_level", ".zoom"},
        {".zoom_style", ".zoom"},
        {".zoom_pointer", ".zoom"},
        {".zoom_follow_caret", ".zoom"},
        {".zoom_follow_focus", ".zoom"},
        {".large_text"},
        {".screen_reader"},
        {"accessibility.read_voice"},
        {"accessibility.read_rate"},
    });
    constexpr auto kHear = std::to_array<Place>({
        {"accessibility.mono_audio"},
        {"accessibility.flash_screen_on_alerts"},
        {"accessibility.live_captions"},
        {"accessibility.captions_source", "accessibility.live_captions"},
        {"accessibility.captions_size", "accessibility.live_captions"},
        {"accessibility.captions_in_screenshots", "accessibility.live_captions"},
    });
    constexpr auto kType = std::to_array<Place>({
        {".sticky_keys"},
        {".slow_keys"},
        {".bounce_keys"},
        {".accessibility_shortcuts"},
        {"accessibility.dictation_language"},
    });
    constexpr auto kPoint = std::to_array<Place>({
        {".hover_click"},
        {".hover_click_delay", ".hover_click"},
        {".mouse_keys"},
        {".mouse_keys_speed", ".mouse_keys"},
    });

    std::string fullKey(std::string_view key) {
      return key.starts_with('.') ? std::string(kInput) + std::string(key.substr(1)) : std::string(key);
    }

    bool isOn(const SettingEntry* row) {
      const auto* toggle = row != nullptr ? std::get_if<ToggleSetting>(&row->control) : nullptr;
      return toggle != nullptr && toggle->checked;
    }

    // The name with its control, and under it what the setting does: these names say little by themselves.
    void addRow(Flex& group, const RowPieces& page, const SettingEntry& row) {
      const float scale = page.scale();
      if (std::holds_alternative<SliderSetting>(row.control)) {
        page.amount(group, &row, row.title);
        return;
      }
      auto control = page.factory().makeEntryControl(row);
      if (control == nullptr) {
        return; // a row that only opens another page: its settings are here
      }
      if (row.subtitle.empty()) {
        page.add(group, pieces::line({}, row.title, std::move(control), scale), {&row});
        return;
      }
      page.add(
          group,
          pieces::titled(row.title, pieces::note(row.subtitle, scale), scale, pieces::Room::Tight, std::move(control)),
          {&row}
      );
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

    const std::array<Group, 4> groups{{
        {"see", kSee, {"zoom", "read-aloud"}},
        {"hear", kHear, {"live-captions"}},
        {"type", kType, {"keyboard-help", "voice-typing"}},
        {"point", kPoint, {"hover-click"}},
    }};
    for (const Group& group : groups) {
      for (const Place& place : group.places) {
        known(fullKey(place.key));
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
          addRow(*grid, page, *row);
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
    auto rest = pieces::pairs(scale);
    addOthers(*rest, [](std::string_view) { return true; });
    if (!rest->children().empty()) {
      content.addChild(pieces::heading(text("more"), scale));
      content.addChild(std::move(rest));
    }
  }

} // namespace settings
