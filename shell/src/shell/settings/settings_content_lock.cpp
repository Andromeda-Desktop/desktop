#include "shell/settings/settings_content_lock.h"

#include "auth/pam_authenticator.h"
#include "dbus/accounts/account_files.h"
#include "i18n/i18n.h"
#include "shell/auth/auth_clock.h"
#include "shell/auth/auth_column.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/clock_style.h"
#include "lockscreen/lock_wallpaper.h"
#include "shell/lockscreen/lock_surface.h"
#include "shell/lockscreen/lock_thumbnail.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_content_wallpaper.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tokens/settings.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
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

    // The picture behind the lock screen: its own or the desktop's; for a video, the still of it once there is one.
    std::string behindPicture(const SettingsLockContext& ctx) {
      const std::string& own = ctx.lock.wallpaper;
      if (own.empty()) {
        return ctx.wallpaper;
      }
      if (lock_wallpaper::liveType(own).empty()) {
        return own;
      }
      std::error_code error;
      const auto still = lock_thumbnail::cachePath(own);
      return std::filesystem::exists(still, error) ? still.string() : ctx.wallpaper;
    }

    // Always light on dark, as the lock screen is.
    std::string ink(float alpha) { return picture::fill(rgbHex(0xFFFFFF), alpha); }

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

    // The lock screen is laid out for a screen of this size, then shown as small as the page needs.
    constexpr float kScreenWidth = 1280.0F;
    constexpr float kScreenHeight = 720.0F;

    // The lock screen as it stands, built by the code that draws it: the clock, date, greeting and password of the
    // chosen layout over its picture. It shows one still moment; nothing in it moves.
    class LockPreview : public Flex {
    public:
      LockPreview(const SettingsLockContext& ctx, float width) : m_scale(width / kScreenWidth) {
        const LockscreenConfig& lock = ctx.lock;
        setFill(colorSpecFromRole(ColorRole::Fill2));
        setRadius(metrics::kGroupRadius * ctx.factory->context().scale);
        setClipChildren(true);
        setSize(width, kScreenHeight * m_scale);
        setMinWidth(width);
        setMinHeight(kScreenHeight * m_scale);

        const Style::PlainDefaults plain; // the stage scales it all
        auto stage = std::make_unique<Node>();
        stage->setParticipatesInLayout(false);
        stage->setHitTestVisible(false);
        stage->setSize(kScreenWidth, kScreenHeight);
        stage->setTransformOrigin(0.0F, 0.0F);
        stage->setScale(m_scale);
        Node& screen = *addChild(std::move(stage));
        if (const std::string picture = behindPicture(ctx); ctx.renderer != nullptr && !picture.empty()) {
          Image* image = nullptr;
          auto node = ui::image({
              .out = &image,
              .fit = ImageFit::Cover,
              .width = kScreenWidth,
              .height = kScreenHeight,
          });
          if (image->load(*ctx.renderer, picture, settings::picture::wallpaperRequest(512)) != ImageLoad::Failed) {
            screen.addChild(std::move(node));
          }
        }
        screen.addChild(
            ui::box({
                .fill = fixedColorSpec(rgba(0.0F, 0.0F, 0.0F, lock.tintIntensity)),
                .width = kScreenWidth,
                .height = kScreenHeight,
            })
        );

        AuthColumn::State state;
        state.user = PamAuthenticator::currentUsername();
        state.login = state.user;
        const char* home = std::getenv("HOME");
        state.avatarPath = accountPicturePath(state.user, home != nullptr ? home : "");
        state.placeholder = i18n::tr("lockscreen.password-placeholder");
        state.ownerMessage = lock.ownerMessage;
        AuthClockOptions clock = lockClockOptions(lock, ctx.h24);
        clock.motion = false;
        // Glass is the compositor's to draw; here the digits show in ink.
        clock.material = "solid";
        fillAuthClock(state, clock, 0, 0);
        AuthGreetingOptions greeting = lockGreetingOptions(lock, 0);
        greeting.motion = false;
        greeting.after = "stay";
        fillAuthGreeting(state, greeting);
        AuthLogoOptions logo = lockLogoOptions(lock, 0);
        logo.motion = false;
        fillAuthLogo(state, logo);
        AuthPlacementInput input{
            .layout = authLayoutFromName(lock.layout),
            .sw = kScreenWidth,
            .sh = kScreenHeight,
            .scale = 1.0F,
            .pointerMoved = true,
            .greeting = !state.greetingText.empty(),
            .logo = state.logo,
        };
        input.clockSize = clockSizeFor(lock.clockSize);
        input.clockFill = clockFillsSpace(lock.clockSize);
        input.clockLines = std::max<int>(1, static_cast<int>(state.clockLines.size()));
        m_place = placeAuth(input);
        m_auth.build(screen, *ctx.animations);
        m_auth.setUnlocking(false, true);
        m_auth.setState(std::move(state));
      }

    protected:
      void doLayout(Renderer& renderer) override {
        Flex::doLayout(renderer);
        m_auth.layout(renderer, m_place, kScreenWidth, 1.0F);
      }

      void doArrange(Renderer& renderer, const LayoutRect& rect) override {
        Flex::doArrange(renderer, rect);
        m_auth.layout(renderer, m_place, kScreenWidth, 1.0F);
      }

    private:
      float m_scale;
      AuthColumn m_auth;
      AuthPlacement m_place;
    };

    // Ryoku draws its own screen: its dial stands for it.
    std::unique_ptr<Flex> ryokuPreview(float width, float scale) {
      Picture drawing(width, pieces::kChoiceWidth, pieces::kChoiceHeight, 14.0F * scale * pieces::kChoiceWidth / width);
      drawing.art([] {
        return rect({0, 0, pieces::kChoiceWidth, pieces::kChoiceHeight}, 0.0F, picture::fill(rgbHex(0x0B0B0D)))
            + dialArt();
      });
      return drawing.take();
    }

    std::unique_ptr<Flex> preview(const SettingsLockContext& ctx, float scale) {
      constexpr const float& kMostWidth = Tokens::componentSettingsLockPreview;
      const float width = std::min(metrics::liveContentWidth(), kMostWidth) * scale;
      auto row = ui::row({.justify = FlexJustify::Center, .fillWidth = true});
      if (ctx.lock.theme == "ryoku" || ctx.animations == nullptr) {
        row->addChild(ryokuPreview(width, scale));
      } else {
        row->addChild(std::make_unique<LockPreview>(ctx, width));
      }
      return row;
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
      const auto* eye = page.row("lockscreen.eye");
      const auto* logo = page.row("lockscreen.logo");
      const auto* loginLogo = page.row("lockscreen.logo_on_login");
      const auto* widgets = page.row("lockscreen_widgets.enabled");
      const auto* theme = page.row("lockscreen.theme");
      const bool more = page.opened(parts, "when-more", {off, dim, quiet, theme, clock, eye, logo, loginLogo, widgets});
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
        page.control(card, eye, text("eye"));
        page.control(card, logo, text("logo"));
        page.control(card, loginLogo, text("logo-login"));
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
      auto ways = group::link(text("ways"), std::move(value), scale, ctx.openUnlock);
      lead(*ways, "lock", scale);
      card.addChild(std::move(ways));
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
          },
          "sun"
      );
    }

    // What plays once nobody uses the lock screen.
    void addSaver(Flex& card, const SettingsLockContext& ctx, const RowPieces& page) {
      const auto* play = page.row("lockscreen.screensaver.play");
      const auto* minutes = page.row("lockscreen.screensaver.minutes");
      const auto* picture = page.row("lockscreen.screensaver.picture");
      const auto* clock = page.row("lockscreen.screensaver.clock");
      const auto when = std::string(enumToKey(kLockSaverPlays, ctx.lock.screensaver.play));
      page.part(
          card, ctx.parts, "saver", text("saver"), i18n::tr("settings.options.lockscreen.screensaver." + when),
          {play, minutes, picture, clock},
          [&](Flex& into) {
            page.control(into, play, text("saver-play"));
            page.control(into, minutes, text("saver-minutes"));
            page.control(into, picture, text("saver-picture"));
            page.control(into, clock, text("saver-clock"));
          },
          "moon"
      );
    }

    // What stands behind the clock, and what shows on the screen as it unlocks or is lost.
    void addBehind(Flex& card, const SettingsLockContext& ctx, const RowPieces& page) {
      const float scale = page.scale();
      const auto* picture = page.row("lockscreen.wallpaper");
      const auto* folder = page.row("lockscreen.wallpaper_directory");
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
          {picture, folder, blur, dim, effects, message},
          [&](Flex& into) {
            page.control(into, picture, text("picture"));
            page.control(into, folder, text("picture-folder"));
            amount(into, blur, "blur");
            amount(into, dim, "dim");
            if (effects != nullptr) {
              page.add(into, pieces::titled(text("effects"), page.several(*effects), scale), {effects});
            }
            page.control(into, message, text("message"));
          },
          "photo"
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
    if (ctx.videoBroken) {
      auto broken = group::card(scale);
      broken->addChild(group::row(text("video-broken"), nullptr, scale, text("video-broken-note")));
      content.addChild(std::move(broken));
    }
    if (lock.theme == "ryoku") {
      content.addChild(pieces::note(text("ryoku-note"), scale));
    }
    auto look = group::card(scale);
    const auto* layout = page.row("lockscreen.layout");
    const auto word = [](const SelectOption& option) { return text("look-" + option.value); };
    // "Your own" is offered only once there is an arrangement of your own.
    if (lock.layout == "custom") {
      page.words(*look, layout, text("layout"), {"picture", "centered", "split", "glance", "minimal", "custom"}, word);
    } else {
      page.words(*look, layout, text("layout"), {"picture", "centered", "split", "glance", "minimal"}, word);
    }
    if (ctx.edit != nullptr) {
      page.add(*look, group::row(text("edit"), page.factory().makeEntryControl(*ctx.edit), scale), {ctx.edit});
    }
    if (ctx.openWallpaper) {
      look->addChild(group::link(text("wallpaper"), lockWallpaperName(lock.wallpaper), scale, ctx.openWallpaper));
    }
    if (group::hasRows(*look)) {
      group::rule(*look, scale);
      content.addChild(std::move(look));
    }

    const OpenPart& parts = ctx.parts;
    addWhen(content, page, parts);

    auto rest = group::card(scale);
    page.words(*rest, page.row("lockscreen.notification_content"), text("notifications"));
    addWays(*rest, ctx, scale);
    addGreeting(*rest, ctx, page);
    addSaver(*rest, ctx, page);
    addBehind(*rest, ctx, page);
    group::rule(*rest, scale);
    content.addChild(std::move(rest));
  }

} // namespace settings
