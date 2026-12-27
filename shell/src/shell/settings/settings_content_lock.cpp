#include "shell/settings/settings_content_lock.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <numbers>
#include <string_view>
#include <utility>
#include <variant>

namespace settings {
  namespace {

    using picture::Place;
    using picture::rect;

    std::string text(std::string_view key) { return i18n::tr("settings.lock-page." + std::string(key)); }

    // Always light on dark, as the lock screen is.
    std::string ink(float alpha) { return picture::fill(rgbHex(0xFFFFFF), alpha); }

    // Where a layout puts the clock, the line under it, and the password.
    std::string layoutArt(std::string_view layout, float dimmed) {
      const std::string dim =
          rect({0, 0, pieces::kChoiceWidth, pieces::kChoiceHeight}, 0.0F, picture::fill(rgbHex(0x000000), dimmed));
      if (layout == "glance") {
        return dim
            + rect({7, 8, 24, 8}, 2.0F, ink(0.95F))
            + rect({7, 19, 32, 3}, 1.5F, ink(0.6F))
            + rect({7, 25, 20, 3}, 1.5F, ink(0.6F))
            + rect({29, 40, 22, 5}, 2.5F, ink(0.45F));
      }
      if (layout == "split") {
        return dim
            + rect({7, 17, 30, 11}, 2.5F, ink(0.95F))
            + rect({7, 31, 20, 3}, 1.5F, ink(0.6F))
            + rect({50, 23, 22, 5}, 2.5F, ink(0.45F));
      }
      if (layout == "minimal") {
        return dim + rect({21, 18, 38, 13}, 3.0F, ink(0.95F));
      }
      if (layout == "custom") {
        return dim
            + rect({8, 8, 26, 9}, 2.0F, ink(0.95F))
            + rect({52, 8, 20, 14}, 3.0F, ink(0.45F))
            + rect({8, 28, 18, 14}, 3.0F, ink(0.45F))
            + rect({46, 36, 26, 5}, 2.5F, ink(0.45F));
      }
      return dim
          + rect({26, 9, 28, 9}, 2.0F, ink(0.95F))
          + rect({32, 21, 16, 3}, 1.5F, ink(0.6F))
          + rect({29, 38, 22, 5}, 2.5F, ink(0.45F));
    }

    // Ryoku's turning dial on black.
    std::string dialArt() {
      std::string out =
          rect({0, 0, pieces::kChoiceWidth, pieces::kChoiceHeight}, 0.0F, picture::fill(rgbHex(0x0B0B0D)));
      constexpr int kMarks = 24;
      for (int i = 0; i < kMarks; ++i) {
        const float turn = static_cast<float>(i) / static_cast<float>(kMarks) * 2.0F * std::numbers::pi_v<float>;
        const float inner = i % 6 == 0 ? 13.0F : 15.5F;
        out += std::format(
            R"(<line x1="{:.1f}" y1="{:.1f}" x2="{:.1f}" y2="{:.1f}" stroke="#ffffff" stroke-opacity="{}" stroke-width="1.2"/>)",
            40.0F + inner * std::cos(turn), 25.0F + inner * std::sin(turn), 40.0F + 18.0F * std::cos(turn),
            25.0F + 18.0F * std::sin(turn), i % 6 == 0 ? "0.95" : "0.5"
        );
      }
      return out + rect({32, 22, 16, 6}, 1.5F, ink(0.95F));
    }

  } // namespace

  void addSettingsLock(Flex& content, const SettingsLockContext& ctx) {
    const RowPieces page(*ctx.factory, ctx.rows);
    const float scale = page.scale();
    const auto& calls = ctx.factory->context();
    const LockscreenConfig& lock = ctx.lock;
    // The idle timers lock the session whether or not the lock screen is turned on.
    const auto timers = [&](Flex& group) {
      page.line(group, page.row("idle.behavior.lock"), i18n::tr("settings.power-page.lock"));
      page.line(group, page.row("idle.behavior.dim"), i18n::tr("settings.power-page.dim"));
    };
    if (!lock.enabled) {
      content.addChild(pieces::note(text("off"), scale));
      auto idle = pieces::pairs(scale);
      timers(*idle);
      content.addChild(std::move(idle));
      return;
    }
    const Miniature mini{
        .renderer = ctx.renderer, .wallpaper = lock.wallpaper.empty() ? ctx.wallpaper : lock.wallpaper
    };
    const bool andromeda = lock.theme != "ryoku";
    const auto both = [&](std::string_view heading, std::unique_ptr<Flex> group) {
      if (!group->children().empty()) {
        content.addChild(pieces::heading(text(heading), scale));
        content.addChild(std::move(group));
      }
    };

    auto look = pieces::pairs(scale);
    std::vector<std::string_view> layouts{"centered", "glance", "split", "minimal"};
    if (andromeda && lock.layout == "custom") {
      layouts.push_back("custom");
    }
    std::vector<pieces::PictureChoice> looks;
    for (const auto layout : layouts) {
      looks.push_back({
          .value = std::string(layout),
          .label = text("look-" + std::string(layout)),
          .selected = andromeda && lock.layout == layout,
          .draw = [mini, layout = std::string(layout), dimmed = lock.tintIntensity](float width) {
            return mini.draw(width, [layout, dimmed] { return layoutArt(layout, dimmed); });
          },
      });
    }
    looks.push_back({
        .value = "ryoku",
        .label = i18n::tr("settings.schema.lockscreen.theme.ryoku"),
        .selected = !andromeda,
        .draw = [mini](float width) { return mini.draw(width, dialArt); },
    });
    page.add(
        *look,
        pieces::titled(
            text("look"),
            pieces::pictures(
                std::move(looks), scale,
                [setAll = calls.setOverrides](const std::string& value) {
                  if (value == "ryoku") {
                    setAll({{{"lockscreen", "theme"}, value}});
                  } else {
                    setAll({{{"lockscreen", "theme"}, std::string("andromeda")}, {{"lockscreen", "layout"}, value}});
                  }
                }
            ),
            scale
        ),
        {page.row("lockscreen.theme"), page.row("lockscreen.layout")}
    );
    auto side = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale});
    page.line(*side, page.row("lockscreen.clock_style"), text("clock"));
    if (ctx.edit != nullptr) {
      page.add(*side, pieces::line({}, text("edit"), page.factory().makeEntryControl(*ctx.edit), scale), {ctx.edit});
    }
    for (const auto& piece : side->children()) {
      piece->setFlexGrow(1.0F);
    }
    if (!side->children().empty()) {
      look->addChild(std::move(side));
    }
    page.amount(
        *look, page.row("lockscreen.blur_intensity"), text("blur"), pieces::amountWord(text("blur-low"), scale),
        pieces::amountWord(text("blur-high"), scale)
    );
    page.amount(
        *look, page.row("lockscreen.tint_intensity"), text("dim"), pieces::amountWord(text("dim-low"), scale),
        pieces::amountWord(text("dim-high"), scale)
    );
    content.addChild(std::move(look));

    auto when = pieces::pairs(scale);
    timers(*when);
    page.line(*when, page.row("lockscreen.lock_before_suspend"), text("before-sleep"));
    page.line(*when, page.row("lockscreen.lock_after_screen_off"), text("screen-off"));
    page.line(*when, page.row("lockscreen.grace_period_seconds"), text("password-after"));
    page.line(*when, page.row("lockscreen.dnd"), text("quiet"));
    both("when", std::move(when));

    auto ways = pieces::pairs(scale);
    page.line(*ways, page.row("lockscreen.fingerprint"), text("finger"));
    page.line(*ways, page.row("lockscreen.face"), text("face"));
    page.line(*ways, page.row("lockscreen.face_on_request"), text("face-tap"));
    if (ctx.manageFaces != nullptr) {
      page.add(
          *ways, pieces::line({}, text("manage"), page.factory().makeEntryControl(*ctx.manageFaces), scale),
          {ctx.manageFaces}
      );
    }
    both("ways", std::move(ways));

    auto on = pieces::pairs(scale);
    if (const auto* row = page.row("lockscreen.notification_content"); row != nullptr) {
      SelectSetting says = std::get<SelectSetting>(row->control);
      says.segmented = true;
      page.add(*on, pieces::line({}, text("notifications"), page.factory().makeSelect(says, row->path), scale), {row});
    }
    page.line(*on, page.row("lockscreen.logo"), text("logo"));
    page.line(*on, page.row("lockscreen.owner_message"), text("message"));
    page.line(*on, page.row("lockscreen_widgets.enabled"), text("widgets"));
    both("on-it", std::move(on));

    if (const auto* greeting = page.row("lockscreen.greeting"); greeting != nullptr) {
      page.add(
          content, pieces::heading(text("greeting"), scale, page.factory().makeEntryControl(*greeting)), {greeting}
      );
      auto how = pieces::pairs(scale);
      page.line(*how, page.row("lockscreen.greeting_text"), text("greeting-text"));
      page.line(*how, page.row("lockscreen.greeting_font"), text("greeting-font"));
      page.line(*how, page.row("lockscreen.greeting_animation"), text("greeting-motion"));
      page.line(*how, page.row("lockscreen.greeting_after"), text("greeting-after"));
      auto moments = pieces::thirds(scale);
      page.line(*moments, page.row("lockscreen.greeting_on_startup"), text("greeting-startup"));
      page.line(*moments, page.row("lockscreen.greeting_on_wake"), text("greeting-wake"));
      page.line(*moments, page.row("lockscreen.greeting_on_lock"), text("greeting-lock"));
      for (auto* group : {&how, &moments}) {
        if (!(*group)->children().empty()) {
          content.addChild(std::move(*group));
        }
      }
    }

    content.addChild(pieces::heading(text("more"), scale));
    auto more = pieces::pairs(scale);
    if (const auto* row = page.row("lockscreen.wallpaper"); row != nullptr) {
      page.add(*more, pieces::titled(text("picture"), page.factory().makeEntryControl(*row), scale), {row});
    }
    page.line(*more, page.row("lockscreen.allow_empty_password"), text("empty-password"));
    content.addChild(std::move(more));
    if (const auto* row = page.row("lockscreen.transition"); row != nullptr) {
      page.add(content, pieces::titled(text("effects"), page.several(*row), scale), {row});
    }
  }

} // namespace settings
