#include "shell/settings/settings_content_lock.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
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
    std::string layoutArt(std::string_view layout) {
      if (layout == "glance") {
        return rect({7, 8, 24, 8}, 2.0F, ink(0.95F))
            + rect({7, 19, 32, 3}, 1.5F, ink(0.6F))
            + rect({7, 25, 20, 3}, 1.5F, ink(0.6F))
            + rect({29, 40, 22, 5}, 2.5F, ink(0.45F));
      }
      if (layout == "split") {
        return rect({7, 17, 30, 11}, 2.5F, ink(0.95F))
            + rect({7, 31, 20, 3}, 1.5F, ink(0.6F))
            + rect({50, 23, 22, 5}, 2.5F, ink(0.45F));
      }
      if (layout == "minimal") {
        return rect({21, 18, 38, 13}, 3.0F, ink(0.95F));
      }
      if (layout == "custom") {
        return rect({8, 8, 26, 9}, 2.0F, ink(0.95F))
            + rect({52, 8, 20, 14}, 3.0F, ink(0.45F))
            + rect({8, 28, 18, 14}, 3.0F, ink(0.45F))
            + rect({46, 36, 26, 5}, 2.5F, ink(0.45F));
      }
      return rect({26, 9, 28, 9}, 2.0F, ink(0.95F))
          + rect({32, 21, 16, 3}, 1.5F, ink(0.6F))
          + rect({29, 38, 22, 5}, 2.5F, ink(0.45F));
    }

    // Ryoku's turning dial on black.
    std::string dialArt() {
      std::string out;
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

    // The lock screen as it stands: its picture, darkened as set, with the layout's blocks in the middle.
    std::unique_ptr<Flex> preview(const SettingsLockContext& ctx, float scale) {
      constexpr float kHeight = 184.0F;
      constexpr float kRadius = 14.0F;
      const float width = metrics::liveContentWidth();
      const LockscreenConfig& lock = ctx.lock;
      Picture drawing(width * scale, width, kHeight, kRadius);
      const bool ryoku = lock.theme == "ryoku";
      if (!ryoku) {
        drawing.wallpaper(
            ctx.renderer, lock.wallpaper.empty() ? ctx.wallpaper : lock.wallpaper, {0, 0, width, kHeight}, kRadius
        );
      }
      drawing.art([width, ryoku, layout = lock.layout, dimmed = lock.tintIntensity] {
        const float zoom = kHeight / pieces::kChoiceHeight;
        return rect(
                   {0, 0, width, kHeight}, 0.0F,
                   ryoku ? picture::fill(rgbHex(0x0B0B0D)) : picture::fill(rgbHex(0x000000), dimmed)
               )
            + std::format(
                   R"svg(<g transform="translate({} 0) scale({})">{}</g>)svg",
                   (width - pieces::kChoiceWidth * zoom) * 0.5F, zoom, ryoku ? dialArt() : layoutArt(layout)
            );
      });
      return drawing.take();
    }

    // The idle timers lock the session whether or not the lock screen is turned on.
    void addTimers(Flex& card, const RowPieces& page) {
      page.control(card, page.row("idle.behavior.lock"), i18n::tr("settings.power-page.lock"));
    }

    void addDimFirst(Flex& card, const RowPieces& page) {
      page.control(card, page.row("idle.behavior.dim"), i18n::tr("settings.power-page.dim"));
    }

    // When it locks; what few change stands behind "More".
    void addWhen(Flex& content, const RowPieces& page, const OpenPart& parts) {
      const float scale = page.scale();
      const auto* off = page.row("lockscreen.lock_after_screen_off");
      const auto* dim = page.row("idle.behavior.dim");
      const auto* quiet = page.row("lockscreen.dnd");
      const auto* clock = page.row("lockscreen.clock_style");
      const auto* logo = page.row("lockscreen.logo");
      const auto* widgets = page.row("lockscreen_widgets.enabled");
      const auto* theme = page.row("lockscreen.theme");
      const bool more = page.opened(parts, "when-more", {off, dim, quiet, theme, clock, logo, widgets});
      Flex& card = group::add(content, text("when"), scale, page.more(parts, "when-more", text("when-more")));
      addTimers(card, page);
      page.control(card, page.row("lockscreen.lock_before_suspend"), text("before-sleep"));
      page.control(card, page.row("lockscreen.grace_period_seconds"), text("password-after"));
      if (more) {
        page.control(card, off, text("screen-off"));
        addDimFirst(card, page);
        page.control(card, quiet, text("quiet"));
        page.words(card, theme, text("look"), {"andromeda", "ryoku"});
        page.control(card, clock, text("clock"));
        page.control(card, logo, text("logo"));
        page.control(card, widgets, text("widgets"));
      }
      group::rule(card, scale);
    }

    // The ways in are set up on Users and password; this row says which are on and leads there.
    void addWays(Flex& card, const SettingsLockContext& ctx, float scale) {
      std::string value = text("password");
      if (ctx.lock.face) {
        value += text("and-face");
      }
      if (ctx.lock.fingerprint) {
        value += text("and-finger");
      }
      card.addChild(group::link(text("ways"), std::move(value), scale, ctx.openUnlock));
    }

    void addGreeting(Flex& card, const SettingsLockContext& ctx, const RowPieces& page) {
      const auto* on = page.row("lockscreen.greeting");
      const auto* words = page.row("lockscreen.greeting_text");
      const auto* font = page.row("lockscreen.greeting_font");
      const auto* motion = page.row("lockscreen.greeting_animation");
      const auto* after = page.row("lockscreen.greeting_after");
      const auto* startup = page.row("lockscreen.greeting_on_startup");
      const auto* wake = page.row("lockscreen.greeting_on_wake");
      const auto* locking = page.row("lockscreen.greeting_on_lock");
      page.part(
          card, ctx.parts, "greeting", text("greeting"), text(ctx.lock.greeting ? "greeting-on" : "greeting-none"),
          {on, words, font, motion, after, startup, wake, locking},
          [&](Flex& into) {
            page.control(into, on, text("greeting-show"));
            page.control(into, words, text("greeting-text"));
            page.control(into, font, text("greeting-font"));
            page.control(into, motion, text("greeting-motion"));
            page.control(into, after, text("greeting-after"));
            page.control(into, startup, text("greeting-startup"));
            page.control(into, wake, text("greeting-wake"));
            page.control(into, locking, text("greeting-lock"));
          }
      );
    }

    // What stands behind the clock, and what shows on the screen as it unlocks or is lost.
    void addBehind(Flex& card, const SettingsLockContext& ctx, const RowPieces& page) {
      const float scale = page.scale();
      const auto* picture = page.row("lockscreen.wallpaper");
      const auto* blur = page.row("lockscreen.blur_intensity");
      const auto* dim = page.row("lockscreen.tint_intensity");
      const auto* effects = page.row("lockscreen.transition");
      const auto* message = page.row("lockscreen.owner_message");
      const auto amount = [&](Flex& into, const SettingEntry* row, const std::string& name) {
        if (row == nullptr) {
          return;
        }
        pieces::Amount value = page.slider(*row, text(name));
        value.low = pieces::amountWord(text(name + "-low"), scale);
        value.high = pieces::amountWord(text(name + "-high"), scale);
        page.add(into, page.sliderRow(text(name), std::move(value)), {row});
      };
      page.part(
          card, ctx.parts, "behind", text("behind"),
          text(ctx.lock.wallpaper.empty() ? "picture-desktop" : "picture-own"),
          {picture, blur, dim, effects, message},
          [&](Flex& into) {
            page.control(into, picture, text("picture"));
            amount(into, blur, "blur");
            amount(into, dim, "dim");
            if (effects != nullptr) {
              page.add(into, pieces::titled(text("effects"), page.several(*effects), scale), {effects});
            }
            page.control(into, message, text("message"));
          }
      );
    }

  } // namespace

  void addSettingsLock(Flex& content, const SettingsLockContext& ctx) {
    const RowPieces page(*ctx.factory, ctx.rows);
    const float scale = page.scale();
    const LockscreenConfig& lock = ctx.lock;
    if (!lock.enabled) {
      content.addChild(pieces::note(text("off"), scale));
      auto idle = group::card(scale);
      addTimers(*idle, page);
      addDimFirst(*idle, page);
      group::rule(*idle, scale);
      content.addChild(std::move(idle));
      return;
    }
    content.addChild(preview(ctx, scale));
    if (lock.theme == "ryoku") {
      content.addChild(pieces::note(text("ryoku-note"), scale));
    }
    auto look = group::card(scale);
    const auto* layout = page.row("lockscreen.layout");
    const auto word = [](const SelectOption& option) { return text("look-" + option.value); };
    // "Your own" is offered only once there is an arrangement of your own.
    if (lock.layout == "custom") {
      page.words(*look, layout, text("layout"), {"centered", "split", "glance", "minimal", "custom"}, word);
    } else {
      page.words(*look, layout, text("layout"), {"centered", "split", "glance", "minimal"}, word);
    }
    if (ctx.edit != nullptr) {
      page.add(*look, group::row(text("edit"), page.factory().makeEntryControl(*ctx.edit), scale), {ctx.edit});
    }
    if (!look->children().empty()) {
      group::rule(*look, scale);
      content.addChild(std::move(look));
    }

    const OpenPart& parts = ctx.parts;
    addWhen(content, page, parts);

    auto rest = group::card(scale);
    page.words(*rest, page.row("lockscreen.notification_content"), text("notifications"));
    addWays(*rest, ctx, scale);
    addGreeting(*rest, ctx, page);
    addBehind(*rest, ctx, page);
    group::rule(*rest, scale);
    content.addChild(std::move(rest));
  }

} // namespace settings
