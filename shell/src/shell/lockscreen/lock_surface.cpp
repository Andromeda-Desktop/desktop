#include "shell/lockscreen/lock_surface.h"
#include "config/locale_settings.h"
#include "core/input/cursor_shape.h"
#include "widgets/placed_widgets.h"

#include "core/shared_worker.h"
#include "compositors/screencopy_capture.h"
#include "config/accessibility_settings.h"
#include "core/files/resource_paths.h"
#include "core/files/wallpaper_library.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "dbus/accounts/account_files.h"
#include "dbus/andromeda/people_service.h"
#include "dbus/link/link_phone_state.h"
#include "notification/app_call.h"
#include "session/power_inhibitors.h"

#include <cstdlib>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include "core/clamp.h"
#include "dbus/mpris/mpris_art.h"
#include "dbus/mpris/mpris_service.h"
#include "ext-session-lock-v1-client-protocol.h"
#include "i18n/i18n.h"
#include "i18n/i18n_service.h"
#include "render/backend/render_backend.h"
#include "render/live/live_art.h"
#include "render/core/render_styles.h"
#include "render/core/shared_texture_cache.h"
#include "render/render_context.h"
#include "render/scene/accessible.h"
#include "session/session_settings.h"
#include "render/scene/wallpaper_node.h"
#include "render/text/font_registry.h"
#include "shell/lockscreen/lock_reason_hint.h"
#include "shell/lockscreen/lock_screen.h"
#include "widgets/lockscreen_login_box.h"
#include "shell/lockscreen/lockscreen_session_actions.h"
#include "shell/lockscreen/lockscreen_widgets_host.h"
#include "shell/osk/osk_settings.h"
#include "session/session_action_meta.h"
#include "session/session_action_runner.h"
#include "system/weather_service.h"
#include "time/time_format.h"
#include "render/animation/motion_service.h"
#include "shell/auth/auth_clock.h"
#include "core/input/key_symbols.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <linux/input-event-codes.h>
#include <memory>
#include <string_view>
#include <tuple>
#include <utility>
#include <wayland-client-core.h>

namespace {
  std::string translateKey(std::string_view key) { return i18n::tr(key); }

  constexpr Logger kLog("lockscreen");

  const ext_session_lock_surface_v1_listener kLockSurfaceListener = {
      .configure = &LockSurface::handleConfigure,
  };

  constexpr float kMediaArtSize = lockscreen_login_box::kRegularMediaArtSize;
  constexpr float kWeatherGlyphSize = 28.0F;
  // The Gaussian sigma in logical px at blur_intensity 1: at the default 0.5 it matches the compositor's backdrop blur.
  constexpr float kBackdropSigma = 37.0F;
  constexpr float kForecastGlyphSize = lockscreen_login_box::kRegularForecastGlyphSize;
  constexpr float kLayoutChipMaxWidth = 96.0F;
  constexpr int kForecastDayCountPaired = 3;
  constexpr int kForecastDayCountAlone = 5;
  constexpr float kWeatherCurrentMinText = 56.0F;

  [[nodiscard]] int fitForecastDays(
      Renderer& renderer, float weatherBudget, float weatherGlyphSize, float forecastGlyphSize, float captionSize,
      int maxDays
  ) {
    if (maxDays <= 0 || weatherBudget <= 0.0F) {
      return 0;
    }
    // Vertical forecast column width is dominated by the hi/lo caption.
    const float tempsW = renderer.measureText("99°/99°", captionSize).width;
    const float dayW = renderer.measureText("Wed", captionSize).width;
    const float colW = std::max({tempsW, dayW, forecastGlyphSize}) + Style::spaceXs;
    const float currentMin = weatherGlyphSize + Style::spaceSm + kWeatherCurrentMinText;
    float remaining = weatherBudget - currentMin - Style::spaceMd;
    if (remaining < colW) {
      return 0;
    }
    const int fit = 1 + static_cast<int>((remaining - colW) / (colW + Style::spaceSm));
    return std::clamp(fit, 0, maxDays);
  }

  [[nodiscard]] float forecastBlockWidth(Renderer& renderer, int dayCount, float forecastGlyphSize, float captionSize) {
    if (dayCount <= 0) {
      return 0.0F;
    }
    const float tempsW = renderer.measureText("99°/99°", captionSize).width;
    const float dayW = renderer.measureText("Wed", captionSize).width;
    const float colW = std::max({tempsW, dayW, forecastGlyphSize}) + Style::spaceXs;
    return colW * static_cast<float>(dayCount) + Style::spaceSm * static_cast<float>(dayCount - 1);
  }

  bool parseColorWallpaperPath(std::string_view path, Color& out) {
    constexpr std::string_view kPrefix = "color:";
    if (!path.starts_with(kPrefix)) {
      return false;
    }
    return tryParseHexColor(path.substr(kPrefix.size()), out);
  }

  [[nodiscard]] ButtonVariant buttonVariantFor(SessionActionButtonVariant variant) {
    switch (variant) {
    case SessionActionButtonVariant::Default:
      return ButtonVariant::Default;
    case SessionActionButtonVariant::Primary:
      return ButtonVariant::Primary;
    case SessionActionButtonVariant::Secondary:
      return ButtonVariant::Secondary;
    case SessionActionButtonVariant::Destructive:
      return ButtonVariant::Destructive;
    case SessionActionButtonVariant::Outline:
      return ButtonVariant::Outline;
    case SessionActionButtonVariant::Ghost:
      return ButtonVariant::Ghost;
    }
    return ButtonVariant::Default;
  }

  // Default/Ghost use SurfaceContainer or clear fills that disappear on the
  // SurfaceContainer login panel; Outline gives a readable Surface chip.
  [[nodiscard]] ButtonVariant lockscreenSessionVariant(SessionActionButtonVariant variant) {
    switch (variant) {
    case SessionActionButtonVariant::Default:
    case SessionActionButtonVariant::Ghost:
      return ButtonVariant::Outline;
    case SessionActionButtonVariant::Primary:
    case SessionActionButtonVariant::Secondary:
    case SessionActionButtonVariant::Destructive:
    case SessionActionButtonVariant::Outline:
      return buttonVariantFor(variant);
    }
    return ButtonVariant::Outline;
  }

  [[nodiscard]] std::string weekdayAbbrev(const std::string& isoDate) {
    if (isoDate.size() != 10) {
      return isoDate;
    }
    std::tm tm{};
    tm.tm_year = std::stoi(isoDate.substr(0, 4)) - 1900;
    tm.tm_mon = std::stoi(isoDate.substr(5, 2)) - 1;
    tm.tm_mday = std::stoi(isoDate.substr(8, 2));
    if (std::mktime(&tm) == -1) {
      return isoDate;
    }
    const std::string weekday = formatStrftime("%a", tm);
    return weekday.empty() ? isoDate : weekday;
  }

  [[nodiscard]] std::string todayIso(std::int32_t utcOffsetSeconds) {
    const auto now = std::chrono::system_clock::now() + std::chrono::seconds{utcOffsetSeconds};
    const std::time_t time = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    gmtime_r(&time, &tm);
    return formatStrftime("%Y-%m-%d", tm);
  }

} // namespace

LockSurface::LockSurface(WaylandConnection& connection, ConfigService* config) : WaylandSurface(connection), m_config(config), m_scene(std::in_place_type<AndromedaScene>) {
  // The lock must cover the screen at once, even before its wallpaper or avatar decodes.
  skipFirstFrameHold();
  m_clockGlass.setOnReady([this] { requestLayout(); });
  m_clockPlacer.setOnReady([this] { requestLayout(); });
  m_clockGlass.setLive([this](const GlassCoverage& mask, int across, int down, std::vector<std::uint8_t>& out) {
    if (width() == 0 || height() == 0) {
      return false;
    }
    const auto w = static_cast<float>(width());
    const auto h = static_cast<float>(height());
    return m_live != nullptr
        && m_live->front(
            {.x = static_cast<float>(mask.x) / w,
             .y = static_cast<float>(mask.y) / h,
             .width = static_cast<float>(mask.width) / w,
             .height = static_cast<float>(mask.height) / h,
             .across = across,
             .down = down},
            out
        );
  });
  {
    auto backgroundLayer = ui::node({});
    backgroundLayer->setZIndex(0);
    m_backgroundLayer = m_root.addChild(std::move(backgroundLayer));
  }

  auto wallpaper = std::make_unique<WallpaperNode>();
  m_wallpaper = static_cast<WallpaperNode*>(m_backgroundLayer->addChild(std::move(wallpaper)));
  m_wallpaper->setZIndex(0);
  m_liveWallpaperLayer = m_backgroundLayer->addChild(ui::node({}));
  m_live = std::make_unique<LivePicture>(*this, *m_liveWallpaperLayer);
  useLiveTicks();

  m_backgroundLayer->addChild(
      ui::box({
          .out = &m_tintOverlay,
          .visible = false,
          .configure = [](Box& box) { box.setZIndex(1); },
      })
  );

  m_backgroundLayer->addChild(
      ui::box({
          .out = &m_backdrop,
          .configure = [](Box& box) { box.setZIndex(-1); },
      })
  );

  {
    auto clockHolder = ui::node({});
    clockHolder->setZIndex(1);
    m_clockHolder = m_root.addChild(std::move(clockHolder));
  }
  {
    auto content = ui::node({});
    content->setZIndex(1);
    m_content = m_root.addChild(std::move(content));
  }
  {
    auto widgetLayer = ui::node({});
    widgetLayer->setZIndex(2);
    m_widgetLayer = m_content->addChild(std::move(widgetLayer));
  }

  m_content->addChild(
      ui::flex(
          FlexDirection::Vertical,
          {
              .out = &m_loginPanel,
              .align = FlexAlign::Stretch,
              .justify = FlexJustify::Start,
              .gap = Style::spaceSm,
              .paddingV = Style::spaceLg,
              .paddingH = Style::spaceLg,
              .configure = [](Flex& flex) { flex.setZIndex(2); },
          }
      )
  );

  m_content->addChild(m_phoneRow.create());

  m_loginPanel->addChild(
      ui::flex(
          FlexDirection::Horizontal,
          {
              .out = &m_infoRow,
              .align = FlexAlign::Center,
              .justify = FlexJustify::Start,
              .gap = Style::spaceMd,
              .widthPolicy = FlexSizePolicy::Fill,
              .heightPolicy = FlexSizePolicy::Content,
              .visible = false,
          }
      )
  );

  m_infoRow->addChild(
      ui::flex(
          FlexDirection::Horizontal,
          {
              .out = &m_mediaBlock,
              .align = FlexAlign::Center,
              .justify = FlexJustify::Start,
              .gap = Style::spaceSm,
              .widthPolicy = FlexSizePolicy::Fill,
              .heightPolicy = FlexSizePolicy::Content,
              .clipChildren = true,
              .flexGrow = 1.0F,
              .visible = false,
          }
      )
  );
  m_mediaBlock->addChild(
      ui::image({
          .out = &m_mediaArt,
          .fit = ImageFit::Cover,
          .radius = kMediaArtSize * 0.5F,
          .width = kMediaArtSize,
          .height = kMediaArtSize,
          .visible = false,
      })
  );
  m_mediaBlock->addChild(
      ui::glyph({
          .out = &m_mediaFallbackGlyph,
          .glyph = "disc",
          .glyphSize = 18.0F,
          .color = colorSpecFromRole(ColorRole::Label2),
          .visible = false,
      })
  );
  m_mediaBlock->addChild(
      ui::flex(
          FlexDirection::Vertical,
          {
              .out = &m_mediaTextColumn,
              .align = FlexAlign::Stretch,
              .justify = FlexJustify::Center,
              .gap = 2.0F,
              .widthPolicy = FlexSizePolicy::Fill,
              .heightPolicy = FlexSizePolicy::Content,
              .clipChildren = true,
              .flexGrow = 1.0F,
          }
      )
  );
  m_mediaTextColumn->addChild(
      ui::label({
          .out = &m_mediaTitle,
          .fontSize = Style::fontSizeBody,
          .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
          .textAlign = TextAlign::Start,
      })
  );
  m_mediaTextColumn->addChild(
      ui::label({
          .out = &m_mediaArtist,
          .fontSize = Style::fontSizeCaption,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
          .textAlign = TextAlign::Start,
      })
  );

  m_infoRow->addChild(
      ui::flex(
          FlexDirection::Horizontal,
          {
              .out = &m_weatherBlock,
              .align = FlexAlign::Center,
              .justify = FlexJustify::End,
              .gap = Style::spaceMd,
              .widthPolicy = FlexSizePolicy::Fill,
              .heightPolicy = FlexSizePolicy::Content,
              .clipChildren = true,
              .flexGrow = 1.0F,
              .visible = false,
          }
      )
  );
  m_weatherBlock->addChild(
      ui::flex(
          FlexDirection::Horizontal,
          {
              .out = &m_weatherCurrent,
              .align = FlexAlign::Center,
              .justify = FlexJustify::Start,
              .gap = Style::spaceSm,
              .widthPolicy = FlexSizePolicy::Content,
              .heightPolicy = FlexSizePolicy::Content,
              .clipChildren = true,
          }
      )
  );
  m_weatherCurrent->addChild(
      ui::glyph({
          .out = &m_weatherGlyph,
          .glyph = "weather-cloud",
          .glyphSize = kWeatherGlyphSize,
          .color = colorSpecFromRole(ColorRole::AccentText),
      })
  );
  m_weatherCurrent->addChild(
      ui::flex(
          FlexDirection::Vertical,
          {
              .out = &m_weatherTextColumn,
              .align = FlexAlign::Stretch,
              .justify = FlexJustify::Center,
              .gap = 2.0F,
              .widthPolicy = FlexSizePolicy::Content,
              .heightPolicy = FlexSizePolicy::Content,
              .clipChildren = true,
          }
      )
  );
  m_weatherTextColumn->addChild(
      ui::label({
          .out = &m_weatherTemp,
          .fontSize = Style::fontSizeBody,
          .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
          .color = colorSpecFromRole(ColorRole::AccentText),
          .maxLines = 1,
          .textAlign = TextAlign::Start,
      })
  );
  m_weatherTextColumn->addChild(
      ui::label({
          .out = &m_weatherMeta,
          .fontSize = Style::fontSizeCaption,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
          .textAlign = TextAlign::Start,
      })
  );
  m_weatherBlock->addChild(
      ui::flex(
          FlexDirection::Horizontal,
          {
              .out = &m_forecastRow,
              .align = FlexAlign::Center,
              .justify = FlexJustify::Start,
              .gap = Style::spaceSm,
              .widthPolicy = FlexSizePolicy::Content,
              .heightPolicy = FlexSizePolicy::Content,
              .clipChildren = true,
          }
      )
  );
  for (auto& column : m_forecastColumns) {
    m_forecastRow->addChild(
        ui::flex(
            FlexDirection::Vertical,
            {
                .out = &column.column,
                .align = FlexAlign::Center,
                .justify = FlexJustify::Center,
                .gap = 2.0F,
                .widthPolicy = FlexSizePolicy::Content,
                .heightPolicy = FlexSizePolicy::Content,
                .visible = false,
            }
        )
    );
    column.column->addChild(
        ui::label({
            .out = &column.day,
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxLines = 1,
            .textAlign = TextAlign::Center,
        })
    );
    column.column->addChild(
        ui::glyph({
            .out = &column.glyph,
            .glyph = "weather-cloud",
            .glyphSize = kForecastGlyphSize,
            .color = colorSpecFromRole(ColorRole::AccentText),
        })
    );
    column.column->addChild(
        ui::label({
            .out = &column.temps,
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxLines = 1,
            .textAlign = TextAlign::Center,
        })
    );
  }

  // Auth panel is a sibling of the login panel (child of root), not a flex row inside it.
  // It floats above (or below) the login box without affecting panel dimensions.
  m_content->addChild(
      ui::flex(
          FlexDirection::Horizontal,
          {
              .out = &m_authPanel,
              .align = FlexAlign::Center,
              .justify = FlexJustify::Center,
              .gap = Style::spaceXs,
              .paddingV = Style::spaceMd,
              .paddingH = Style::spaceMd,
              .widthPolicy = FlexSizePolicy::Fill,
              .heightPolicy = FlexSizePolicy::Content,
              .visible = false,
              .participatesInLayout = false,
              .configure = [](Flex& flex) { flex.setZIndex(7); },
          }
      )
  );
  m_authPanel->addChild(
      ui::label({
          .out = &m_authLabel,
          .fontSize = Style::fontSizeCaption,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
          .textAlign = TextAlign::Center,
          .configure = [](Label& label) {
            label.setZIndex(2);
            label.setFlexGrow(1.0F);
          },
      })
  );

  m_loginPanel->addChild(
      ui::flex(
          FlexDirection::Horizontal,
          {
              .out = &m_loginContentRow,
              .align = FlexAlign::Center,
              .justify = FlexJustify::Start,
              .gap = Style::spaceSm,
              .widthPolicy = FlexSizePolicy::Fill,
              .heightPolicy = FlexSizePolicy::Content,
          }
      )
  );

  m_loginContentRow->addChild(
      ui::button({
          .out = &m_layoutChip,
          .text = "",
          .glyph = "keyboard",
          .fontSize = Style::fontSizeCaption,
          .variant = ButtonVariant::Secondary,
          .visible = false,
          .onClick =
              [this] {
                if (m_onCycleLayout) {
                  m_onCycleLayout();
                }
              },
          .configure = [](Button& button) { button.setZIndex(2); },
      })
  );

  m_loginContentRow->addChild(
      ui::input({
          .out = &m_passwordField,
          .placeholder = i18n::tr("lockscreen.password-placeholder"),
          .passwordMode = true,
          .onChange =
              [this](const std::string& value) {
                if (m_onPasswordChanged) {
                  m_onPasswordChanged(value);
                }
              },
          .onSubmit =
              [this](const std::string& /*value*/) {
                if (m_onLogin) {
                  m_onLogin();
                }
              },
          .configure =
              [](Input& input) {
                input.setZIndex(2);
                input.setFlexGrow(1.0F);
              },
      })
  );

  m_loginContentRow->addChild(
      ui::button({
          .out = &m_passwordRevealButton,
          .text = "",
          .glyph = "eye",
          .glyphSize = 16.0F,
          .variant = ButtonVariant::Ghost,
          .onClick =
              [this] {
                if (m_passwordField == nullptr) {
                  return;
                }
                const bool revealed = !m_passwordField->passwordRevealed();
                m_passwordField->setPasswordRevealed(revealed);
                if (m_passwordRevealButton != nullptr) {
                  m_passwordRevealButton->setGlyph(revealed ? "eye-off" : "eye");
                }
              },
          .configure = [](Button& button) { button.setZIndex(2); },
      })
  );

  m_loginContentRow->addChild(
      ui::button({
          .out = &m_loginButton,
          .text = "",
          .glyph = "check",
          .glyphSize = 16.0F,
          .variant = ButtonVariant::Primary,
          .onClick =
              [this] {
                if (m_onLogin) {
                  m_onLogin();
                }
              },
          .configure = [](Button& button) { button.setZIndex(2); },
      })
  );

  m_loginPanel->addChild(
      ui::flex(
          FlexDirection::Horizontal,
          {
              .out = &m_sessionRow,
              .align = FlexAlign::Stretch,
              .justify = FlexJustify::SpaceBetween,
              .gap = Style::spaceSm,
              .widthPolicy = FlexSizePolicy::Fill,
              .heightPolicy = FlexSizePolicy::Content,
              .visible = false,
          }
      )
  );

  {
    auto transitionCover = std::make_unique<LockscreenTransitionCover>();
    transitionCover->setVisible(false);
    transitionCover->setZIndex(1000);
    m_transitionCover = static_cast<LockscreenTransitionCover*>(m_root.addChild(std::move(transitionCover)));
  }

  m_inputDispatcher.setSceneRoot(&m_root);
  m_inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_connection.setCursorShape(serial, std::to_underlying(shape));
  });

  setSceneRoot(&m_root);
  setAnimationManager(&m_animations);
  m_root.setAnimationManager(&m_animations);
  // A configure that repeats the current size changes nothing; laying out on each one redrew the lock at 60 Hz when a
  // compositor configured on every output commit.
  setConfigureCallback([this](std::uint32_t width, std::uint32_t height) {
    if (width != m_configuredWidth || height != m_configuredHeight) {
      m_configuredWidth = width;
      m_configuredHeight = height;
      requestLayout();
    }
  });
  setPrepareFrameCallback([this](bool needsUpdate, bool needsLayout) { prepareFrame(needsUpdate, needsLayout); });

  if (m_config != nullptr && lockscreenSettings(m_config->config()).theme == "ryoku") {
    (void)text::registerFontFile(paths::assetPath("fonts/Outfit-Black.ttf"));
    m_scene.emplace<RyokuScene>().scene.build(*m_content, m_animations);
    startRyokuSweep();
  } else {
    auto& column = std::get<AndromedaScene>(m_scene).column;
    column.build(*m_content, m_animations, m_clockHolder);
    column.setOnUnlockShown([this] {
      applyBackdrop();
      m_clockGlass.fade(*this, std::get<AndromedaScene>(m_scene).column);
      syncChromeShown();
    });
    column.eye().setOnMove([this] { requestRedraw(); });
    m_cards.build(column.restLayer());
    m_callCard.build(*m_content);
    m_timerCard.build(*m_content);
    m_chrome.build(*m_content);
    m_chrome.setOnActivate([this](AuthChrome::Hit hit) {
      noteInput();
      if (hit.target == AuthChrome::Target::Peek) {
        m_peek.toggle();
        return;
      }
      pressChrome(hit);
      requestLayout();
    });
    m_peek.setOnChange([this] {
      kLog.debug("{}", m_peek.shown() ? "password shown while its button is held" : "password hidden again");
      if (!m_peek.shown()) {
        invalidateSleepFrame();
        discardPendingFrameCallback();
      }
      requestLayout();
    });
    m_alert.build(*m_content);
    attachKeyboard();
    startAndromedaClock();
  }
  m_saver = std::make_unique<LockSaver>(*this, m_root, *m_backgroundLayer, *m_content, m_animations);
  m_saver->setOnMove([this] {
    if (auto* andromeda = std::get_if<AndromedaScene>(&m_scene)) {
      andromeda->column.setClockGone(m_saver->takesClock() ? m_saver->shown() : 0.0F);
      m_clockGlass.fade(*this, andromeda->column);
    }
    applyBackdrop();
  });
  requestUpdate();
}

// The dial sweeps smoothly for 20 s after the lock appears or any input, then steps once a second: a lock screen left
// on the desk draws one frame a second instead of sixty.
void LockSurface::startRyokuSweep() {
  auto* ryoku = std::get_if<RyokuScene>(&m_scene);
  if (ryoku == nullptr) {
    return;
  }
  if (const auto* sweep = std::get_if<RyokuScene::Sweep>(&ryoku->dial)) {
    m_animations.cancel(sweep->animation);
  }
  auto& sweep = ryoku->dial.emplace<RyokuScene::Sweep>();
  sweep.animation = m_animations.animateTimer(
      0.0F, 1.0F, 20000.0F, Easing::Linear,
      [this, ryoku](float /*progress*/) {
        if (ryoku->scene.tick(true)) {
          requestLayout();
        }
      },
      [this, ryoku]() { startRyokuStepping(*ryoku); },
      this
  );
}

void LockSurface::startRyokuStepping(RyokuScene& ryoku) {
  const auto step = [this, &ryoku]() {
    if (m_saver->shown() >= 1.0F) {
      return; // the dial has faded; the input that brings it back starts the sweep
    }
    if (ryoku.scene.tick(false)) {
      requestLayout();
    } else {
      requestRedraw();
    }
  };
  const auto sinceEpoch = std::chrono::system_clock::now().time_since_epoch();
  const auto intoSecond = std::chrono::duration_cast<std::chrono::milliseconds>(sinceEpoch).count() % 1000;
  auto& clock = ryoku.dial.emplace<RyokuScene::Stepping>().clock;
  clock.start(std::chrono::milliseconds(1000 - intoSecond), [&clock, step]() {
    step();
    clock.startRepeating(std::chrono::seconds(1), step);
  });
}

LockSurface::~LockSurface() {
  m_saver.reset();
  m_live.reset();
  invalidateSleepFrame();
  m_aliveGuard.reset();
  releaseCaptureTextures();
  m_connection.unregisterSurface(m_surface);
  if (m_lockSurface != nullptr) {
    // If get_lock_surface raced with the output disappearing server-side, some
    // compositors (e.g. Hyprland) silently drop the request without binding the
    // new object id. The compositor otherwise sends the first configure event
    // immediately, so "output gone and no configure ever received" identifies
    // such a zombie proxy: sending its destructor request would be answered
    // with a fatal invalid-object protocol error. Destroy it client-side only.
    const bool outputGone = m_connection.findOutputByWl(m_output) == nullptr;
    if (!m_receivedConfigure && outputGone) {
      wl_proxy_destroy(reinterpret_cast<wl_proxy*>(m_lockSurface));
    } else {
      ext_session_lock_surface_v1_destroy(m_lockSurface);
    }
    m_lockSurface = nullptr;
  }
}

void LockSurface::setNoticeProvider(LockNoticeProvider notices) {
  m_notices = std::move(notices);
  requestUpdate();
}

void LockSurface::setTimers(LockTimers timers) {
  m_timers = std::move(timers);
  requestUpdate();
}

void LockSurface::setPhoneServices(const LinkPhoneState* link) {
  m_link = link;
  m_phoneRow.setServices(link);
  requestUpdate();
}

void LockSurface::setLoginBoxServices(
    SessionActionRunner* sessionActions, MprisService* mpris, const WeatherService* weather, HttpClient* httpClient
) {
  m_sessionActions = sessionActions;
  m_mpris = mpris;
  m_weather = weather;
  m_httpClient = httpClient;
  rebuildSessionButtons();
  requestUpdate();
}

bool LockSurface::initialize(ext_session_lock_v1* lock, wl_output* output, std::int32_t scale) {
  if (lock == nullptr || output == nullptr || renderContext() == nullptr) {
    return false;
  }

  if (const auto* outputInfo = m_connection.findOutputByWl(output); outputInfo != nullptr) {
    setConfiguredScaleNumerator(
        outputInfo->configuredScaleNumerator > 0 ? static_cast<std::uint32_t>(outputInfo->configuredScaleNumerator) : 1U
    );
    setBufferScale(outputInfo->scale);
  } else {
    setBufferScale(scale);
  }

  // Upload the immutable cover before the lock request is flushed. The first
  // configured lock-surface frame can then be the captured desktop immediately.
  if (m_transitionPhase == TransitionPhase::Cover && !ensureTransitionCaptureTexture()) {
    m_transitionPhase = TransitionPhase::Disabled;
    m_transitionProgress = 1.0F;
    syncTransitionCover();
  }

  if (!createWlSurface()) {
    return false;
  }

  // Keep the lock surface out of text-input-v3; it can leave Chromium's fcitx
  // context inactive after unlock. Password input still uses wl_keyboard.

  m_output = output;
  m_connection.registerSurfaceOutput(m_surface, output);
  m_lockSurface = ext_session_lock_v1_get_lock_surface(lock, m_surface, output);
  if (m_lockSurface == nullptr) {
    destroySurface();
    return false;
  }

  if (ext_session_lock_surface_v1_add_listener(m_lockSurface, &kLockSurfaceListener, this) != 0) {
    ext_session_lock_surface_v1_destroy(m_lockSurface);
    m_lockSurface = nullptr;
    destroySurface();
    return false;
  }

  setAccessibleTitle(i18n::tr("lockscreen.window-title"));
  setRunning(true);
  return true;
}

void LockSurface::syncOutputScale(std::int32_t bufferScale, std::uint32_t configuredScaleNumerator) {
  updateOutputScale(bufferScale, configuredScaleNumerator);
}

void LockSurface::setLockedState(bool locked) {
  if (m_locked == locked) {
    return;
  }
  m_locked = locked;
  setPower(PowerIdle{});
  if (m_locked) {
    m_pointerMoved = false;
    if (auto* andromeda = std::get_if<AndromedaScene>(&m_scene)) {
      m_unlockIdle.stop();
      andromeda->column.setUnlocking(false, true);
    }
    // Never carry a revealed password across lock cycles.
    if (m_passwordField != nullptr) {
      m_passwordField->setPasswordRevealed(false);
    }
    if (m_passwordRevealButton != nullptr) {
      m_passwordRevealButton->setGlyph("eye");
    }
    focusPasswordField();
  } else {
    m_introAfterEnter = {};
    m_introHeld = {};
    m_inputDispatcher.setFocus(nullptr);
  }
  requestUpdate();
}

bool LockSurface::passwordFieldContainsPoint(float sceneX, float sceneY) const {
  return m_passwordField != nullptr && m_passwordField->containsScenePoint(sceneX, sceneY);
}

void LockSurface::focusPasswordField() {
  if (!m_locked || m_blackout || m_passwordField == nullptr) {
    return;
  }
  m_inputDispatcher.setFocus(m_passwordField->inputArea());
}

void LockSurface::setPromptState(
    std::string user, std::string_view password, std::string status, bool error, bool authenticating
) {
  if (m_user == user
      && m_password.text() == password
      && m_status == status
      && m_error == error
      && m_authenticating == authenticating) {
    return;
  }
  const bool input = m_password.text() != password || m_authenticating != authenticating;
  m_user = std::move(user);
  m_password = security::SecureBuffer(password);
  m_status = std::move(status);
  m_error = error;
  m_authenticating = authenticating;
  // The first typed character, on any display, starts the unlock where the column always shows.
  if (input) {
    const auto* andromeda = std::get_if<AndromedaScene>(&m_scene);
    if (andromeda != nullptr && authLayout() != AuthLayout::Glance && !m_password.empty()) {
      startUnlocking();
    } else if (andromeda != nullptr && andromeda->column.unlocking()) {
      restartUnlockIdle();
    }
  }
  if (m_password.empty() || m_authenticating) {
    m_peek.end();
  } else if (input) {
    m_peek.typed();
  }
  requestUpdate();
}

void LockSurface::setKeyboardIndicators(
    bool capsLock, bool hasMultipleLayouts, bool layoutSwitchable, std::string layoutLabel
) {
  if (m_capsLock == capsLock
      && m_hasMultipleLayouts == hasMultipleLayouts
      && m_layoutSwitchable == layoutSwitchable
      && m_layoutLabel == layoutLabel) {
    return;
  }
  m_capsLock = capsLock;
  m_hasMultipleLayouts = hasMultipleLayouts;
  m_layoutSwitchable = layoutSwitchable;
  m_layoutLabel = std::move(layoutLabel);
  requestUpdate();
}

void LockSurface::setKeyNotice(std::string notice) {
  if (m_keyNotice == notice) {
    return;
  }
  m_keyNotice = std::move(notice);
  requestUpdate();
}

void LockSurface::setWallpaperPath(std::string wallpaperPath) {
  if (m_wallpaperPath == wallpaperPath) {
    return;
  }

  // Keep the current wallpaper visible until applyWallpaperTexture() loads the new path.
  m_wallpaperPath = std::move(wallpaperPath);
  m_wallpaperDirty = true;
  requestLayout();
}

void LockSurface::setWallpaperFillMode(WallpaperFillMode fillMode) {
  if (m_wallpaperFillMode == fillMode) {
    return;
  }
  m_wallpaperFillMode = fillMode;
  if (m_wallpaper != nullptr) {
    m_wallpaper->setFillMode(m_wallpaperFillMode);
  }
  // The blurred copy is composed for the fill mode.
  requestLayout();
}

void LockSurface::setWallpaperSpan(const WallpaperSpanParams& span) {
  if (m_wallpaperSpan == span) {
    return;
  }
  m_wallpaperSpan = span;
  if (m_wallpaper != nullptr) {
    m_wallpaper->setSpan(m_wallpaperSpan);
  }
  requestLayout();
}

void LockSurface::setWallpaperCoverage(TextureCoverage coverage) {
  if (m_wallpaperCoverage == coverage) {
    return;
  }
  m_wallpaperCoverage = coverage;
  m_wallpaperDirty = true;
  requestLayout();
}

void LockSurface::setWallpaperFillColor(Color fillColor) {
  if (m_wallpaperFillColor == fillColor) {
    return;
  }
  m_wallpaperFillColor = fillColor;
  if (m_wallpaper != nullptr) {
    m_wallpaper->setFillColor(m_wallpaperFillColor);
  }
  if (m_backdrop != nullptr) {
    m_backdrop->setVisible(m_wallpaperFillColor.a > 0.0F);
    m_backdrop->setStyle(
        RoundedRectStyle{
            .fill = m_wallpaperFillColor,
            .fillMode = FillMode::Solid,
        }
    );
  }
  requestLayout();
}

void LockSurface::setDesktopCapture(std::optional<ScreencopyImage> capture) {
  m_desktopCapture = std::move(capture);
  releaseCaptureTextures();
  requestLayout();
}

void LockSurface::configureTransition(
    std::optional<LockscreenTransitionKind> transition, const LockscreenTransitionParams& params
) {
  invalidateSleepFrame();
  cancelTransitionAnimation();
  m_transitionParams = params;
  m_transitionProgress = 1.0F;
  m_enterTransitionRequested = false;

  if (std::holds_alternative<RyokuScene>(m_scene)
      || !transition.has_value()
      || m_blackout
      || !m_desktopCapture.has_value()
      || m_desktopCapture->rgba.empty()) {
    m_transitionPhase = TransitionPhase::Disabled;
    syncTransitionCover();
    return;
  }

  m_transition = *transition;
  m_transitionProgress = 0.0F;
  m_transitionPhase = TransitionPhase::Cover;
  syncTransitionCover();
  requestLayout();
}

void LockSurface::startEnterTransition() {
  m_enterTransitionRequested = true;
  if (m_transitionPhase == TransitionPhase::Ready) {
    beginEnterAnimation();
  }
}

void LockSurface::startExitTransition(bool fades) {
  m_peek.end();
  invalidateSleepFrame();
  m_enterTransitionRequested = false;
  // It smiles behind whatever takes the lock screen away; how long that takes does not depend on it.
  if (auto* andromeda = std::get_if<AndromedaScene>(&m_scene)) {
    andromeda->column.eye().playAccepted();
  }
  if (m_transitionPhase == TransitionPhase::ExitComplete
      || m_transitionPhase == TransitionPhase::Exiting) {
    return;
  }

  if (auto* ryoku = std::get_if<RyokuScene>(&m_scene); ryoku != nullptr && !m_blackout) {
    m_transitionPhase = TransitionPhase::Exiting;
    ryoku->scene.playGranted([this]() {
      m_transitionPhase = TransitionPhase::ExitComplete;
      notifyTransitionStateChanged();
    });
    requestRedraw();
    return;
  }

  // The compositor fades the last frame over the desktop as it is now. A transition of this surface can only end on the
  // picture taken when the session locked.
  if (fades && !m_blackout && dsk() != nullptr && dsk()->fadeOutOnUnlock()) {
    cancelTransitionAnimation();
    m_transitionPhase = TransitionPhase::ExitComplete;
    notifyTransitionStateChanged();
    return;
  }

  if (m_transitionPhase != TransitionPhase::Disabled && m_transitionCaptureTexture.id == 0) {
    (void)ensureTransitionCaptureTexture();
  }
  if (m_transitionPhase == TransitionPhase::Disabled || m_transitionCaptureTexture.id == 0) {
    m_transitionPhase = TransitionPhase::ExitComplete;
    notifyTransitionStateChanged();
    return;
  }

  cancelTransitionAnimation();
  syncTransitionCover();
  if (m_transitionProgress <= 0.0F) {
    m_transitionProgress = 0.0F;
    m_transitionPhase = TransitionPhase::ExitComplete;
    syncTransitionCover();
    notifyTransitionStateChanged();
    return;
  }

  m_transitionPhase = TransitionPhase::Exiting;
  syncTransitionCover();
  const float durationMs = kUnlockTransitionDurationMs * m_transitionProgress;
  // Timer: the shader transition runs for its full duration.
  m_transitionAnimation = m_animations.animateTimer(
      m_transitionProgress, 0.0F, durationMs, Easing::EaseInOutCubic,
      [this](float progress) {
        m_transitionProgress = progress;
        syncTransitionCover();
      },
      [this] {
        m_transitionAnimation = 0;
        m_transitionProgress = 0.0F;
        // Ends here and not on a last frame's callback: when the frame before already showed progress 0, that frame
        // changes nothing, is not committed, and its callback never comes.
        m_transitionPhase = TransitionPhase::ExitComplete;
        syncTransitionCover();
        notifyTransitionStateChanged();
      },
      this
  );
  requestRedraw();
}

void LockSurface::suppressEntryTransition() {
  const bool entering = m_transitionPhase == TransitionPhase::Cover
      || m_transitionPhase == TransitionPhase::FinalPrime
      || m_transitionPhase == TransitionPhase::Ready
      || m_transitionPhase == TransitionPhase::Entering
      || m_transitionPhase == TransitionPhase::EnterEndpoint;
  if (entering) {
    invalidateSleepFrame();
    discardPendingFrameCallback();
  }
  cancelTransitionAnimation();
  m_enterTransitionRequested = false;
  m_transitionPhase = TransitionPhase::Disabled;
  m_transitionProgress = 1.0F;
  auto captureTexture = std::exchange(m_transitionCaptureTexture, {});
  syncTransitionCover();
  notifyTransitionStateChanged();
  if (captureTexture.id != 0 && renderContext() != nullptr) {
    renderContext()->backend().makeCurrentNoSurface();
    renderContext()->textureManager().unload(captureTexture);
  }
  m_desktopCapture.reset();
  requestLayout();
  requestRedraw();
}

bool LockSurface::transitionInputReady() const noexcept {
  return m_transitionPhase == TransitionPhase::Disabled || m_transitionPhase == TransitionPhase::Stable;
}

bool LockSurface::exitTransitionComplete() const noexcept {
  return !m_plainOnScreen
      && (m_transitionPhase == TransitionPhase::Disabled || m_transitionPhase == TransitionPhase::ExitComplete);
}

void LockSurface::setBackgroundStyle(float blurIntensity, float tintIntensity) {
  if (m_blurIntensity == blurIntensity && m_tintIntensity == tintIntensity) {
    return;
  }
  m_blurIntensity = blurIntensity;
  m_tintIntensity = tintIntensity;
  m_wallpaperDirty = true;
  requestLayout();
}

void LockSurface::setLiveWallpaper(bool live) {
  if (m_liveWallpaper == live) {
    return;
  }
  m_liveWallpaper = live;
  requestLayout();
}

void LockSurface::setLivePace(const LivePace& pace) {
  m_live->setPace(pace);
  m_saver->setPace(pace);
}

void LockSurface::tickLivePicture() {
  if (m_live->tick()) {
    m_clockGlass.follow(m_connection, *this);
  }
  m_saver->tick();
}

void LockSurface::showSaver(const std::string& picture, bool clock) {
  if (!m_locked || m_blackout || m_saver->wanted()) {
    return;
  }
  m_saver->setPicture(picture);
  m_saver->setClock(clock, std::holds_alternative<AndromedaScene>(m_scene));
  m_saver->show(
      m_textureCache, renderContext() != nullptr ? &renderContext()->backend() : nullptr, m_wallpaperCoverage
  );
}

void LockSurface::hideSaver(bool instant) { m_saver->hide(instant); }

bool LockSurface::restsForSaver() const {
  const auto* andromeda = std::get_if<AndromedaScene>(&m_scene);
  return m_locked && transitionInputReady() && std::holds_alternative<PowerIdle>(m_power) && !m_peopleOpen
      && !m_keyboard.open() && (andromeda == nullptr || !andromeda->column.unlocking());
}

void LockSurface::useLiveTicks() {
  setFrameTickCallback([this](float) { tickLivePicture(); }, FrameTicks::OnRequest);
}

void LockSurface::depthMasksChanged() {
  m_clockGlass.forget();
  requestLayout();
}

ClockBackdrop LockSurface::clockBackdrop(float screenWidth, float screenHeight) const {
  // A part of a still in front of the clock would stand over what moves. A live wallpaper of our own tells what stands
  // in front of it in every frame.
  const bool art = wallpaper_library::isArt(m_shownWallpaperPath);
  if (m_liveWallpaper
      || (!art && LivePicture::takes(m_shownWallpaperPath))
      || m_shownWallpaperPath.empty()
      || Style::reduceTransparency()) {
    return {};
  }
  return {
      .wallpaper = m_shownWallpaperPath,
      .view =
          {.screenWidth = screenWidth,
           .screenHeight = screenHeight,
           .fillMode = m_wallpaperFillMode,
           .span = art ? WallpaperSpanParams{} : m_wallpaperSpan},
  };
}

void LockSurface::setBlackout(bool blackout) {
  if (m_blackout == blackout) {
    return;
  }
  invalidateSleepFrame();
  m_blackout = blackout;
  if (m_blackout) {
    m_keyboard.setOpen(false);
    setPower(PowerIdle{});
    m_inputDispatcher.setFocus(nullptr);
    cancelTransitionAnimation();
    m_transitionPhase = TransitionPhase::Disabled;
    m_transitionProgress = 1.0F;
    syncTransitionCover();
    notifyTransitionStateChanged();
  }
  requestLayout();
}

void LockSurface::setOnLogin(std::function<void()> onLogin) { m_onLogin = std::move(onLogin); }

void LockSurface::setOnAppCall(std::function<void(std::uint32_t id, bool accept)> onAppCall) {
  m_onAppCall = std::move(onAppCall);
}

void LockSurface::setOnDeclineCall(std::function<void(const std::string&)> onDeclineCall) {
  m_onDeclineCall = std::move(onDeclineCall);
}

void LockSurface::setOnCycleLayout(std::function<void()> onCycleLayout) { m_onCycleLayout = std::move(onCycleLayout); }

void LockSurface::setOnPasswordChanged(std::function<void(const std::string&)> onPasswordChanged) {
  m_onPasswordChanged = std::move(onPasswordChanged);
}

void LockSurface::selectAllPassword() {
  if (m_passwordField == nullptr) {
    return;
  }
  m_passwordField->selectAll();
  requestLayout();
}

void LockSurface::clearPasswordSelection() {
  if (m_passwordField == nullptr) {
    return;
  }
  m_passwordField->clearSelection();
  requestLayout();
}

void LockSurface::onPointerEvent(const PointerEvent& event) {
  startRyokuSweep();
  if (m_blackout) {
    return;
  }

  switch (event.type) {
  case PointerEvent::Type::Enter:
    m_inputDispatcher.pointerEnter(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
    break;
  case PointerEvent::Type::Leave:
    m_peek.released();
    m_keyboard.release(OskModel::kMouse);
    m_inputDispatcher.pointerLeave();
    if (m_chrome.pointAt(-1.0F, -1.0F)) {
      requestLayout();
    }
    break;
  case PointerEvent::Type::Motion:
    m_keyboard.move(OskModel::kMouse, static_cast<float>(event.sx), static_cast<float>(event.sy));
    m_inputDispatcher.pointerMotion(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
    if (!m_pointerMoved) {
      m_pointerMoved = true;
      requestLayout();
    }
    if (auto* andromeda = std::get_if<AndromedaScene>(&m_scene); andromeda != nullptr && m_locked) {
      andromeda->column.eye().lookAt(static_cast<float>(event.sx), static_cast<float>(event.sy));
    }
    if (std::holds_alternative<AndromedaScene>(m_scene)
        && m_chrome.pointAt(static_cast<float>(event.sx), static_cast<float>(event.sy))) {
      requestLayout();
    }
    if (const auto* menu = std::get_if<PowerMenu>(&m_power)) {
      const AuthChrome::Hit hit = m_chrome.hitTest(static_cast<float>(event.sx), static_cast<float>(event.sy));
      const int hover = hit.target == AuthChrome::Target::Item ? hit.index : -1;
      if (hover != menu->hover) {
        setPower(PowerMenu{hover});
      }
    } else if (m_peopleOpen) {
      const AuthChrome::Hit hit = m_chrome.hitTest(static_cast<float>(event.sx), static_cast<float>(event.sy));
      const int hover = hit.target == AuthChrome::Target::Person ? hit.index : -1;
      if (hover != m_peopleHover) {
        m_peopleHover = hover;
        requestLayout();
      }
    }
    noteInput();
    break;
  case PointerEvent::Type::Button: {
    const bool pressed = event.pressed;
    const auto x = static_cast<float>(event.sx);
    const auto y = static_cast<float>(event.sy);
    if (m_locked && pressed) {
      finishIntro();
    }
    // The inhibitor alert is modal: it takes every press until Cancel or the destructive button.
    if (m_locked && pressed && m_alert.shown()) {
      const LockAlert::Hit hit = m_alert.hitTest(x, y);
      const auto* asking = std::get_if<PowerAlert>(&m_power);
      if (asking != nullptr && (hit == LockAlert::Hit::Cancel || hit == LockAlert::Hit::Confirm)) {
        const int action = asking->action;
        setPower(PowerIdle{});
        if (hit == LockAlert::Hit::Confirm) {
          runPower(action, true);
        }
      }
      break;
    }
    auto* andromeda = std::get_if<AndromedaScene>(&m_scene);
    if (!pressed) {
      m_peek.released();
      m_keyboard.release(OskModel::kMouse);
    } else if (event.button == BTN_LEFT && keyboardPress(OskModel::kMouse, x, y)) {
      break;
    }
    // A finger on the password field needs something to type with; a mouse has a keyboard next to it unless the user
    // asked for a click to open it too.
    if (m_locked
        && pressed
        && andromeda != nullptr
        && m_config != nullptr
        && onScreenKeyboardSettings(m_config->config()).enabled
        && opensOnPress(onScreenKeyboardSettings(m_config->config()).open, event.touch)
        && andromeda->column.capsule().contains(x, y)
        && !andromeda->column.faceHit(x, y)
        && !andromeda->column.peekRect().contains(x, y)) {
      m_keyboard.setOpen(true);
    }
    if (m_locked && pressed && andromeda != nullptr && m_chrome.focusedArea() != nullptr) {
      m_chrome.dropFocus();
      focusPasswordField();
      requestLayout();
    }
    if (m_locked && pressed && andromeda != nullptr && handleChromePress(x, y)) {
      requestLayout();
      break;
    }
    if (m_locked && pressed && andromeda != nullptr && m_onFaceRequest && andromeda->column.faceHit(x, y)) {
      m_onFaceRequest();
      focusPasswordField();
      requestLayout();
      break;
    }
    const bool answers = m_callCard.answerHit(x, y);
    if (m_locked && pressed && (answers || m_callCard.declineHit(x, y))) {
      if (const std::uint32_t id = m_callCard.state().appCall; id != 0) {
        m_appCallPending = {id, answers};
        if (m_onAppCall) {
          m_onAppCall(id, answers);
        }
      } else {
        m_declinePending = m_callCard.state().deviceId;
        if (m_onDeclineCall) {
          m_onDeclineCall(m_declinePending);
        }
      }
      focusPasswordField();
      requestLayout();
    }
    if (m_locked && pressed && m_timerCard.shown()) {
      const LockTimerCard::Hit hit = m_timerCard.hitTest(x, y);
      const bool alarm = m_timerCard.state().alarm.has_value();
      const auto& answer = hit == LockTimerCard::Hit::Stop ? (alarm ? m_timers.stopAlarm : m_timers.stop)
                                                           : (alarm ? m_timers.snoozeAlarm : m_timers.addMinute);
      if (hit != LockTimerCard::Hit::None && answer) {
        answer(alarm ? m_timerCard.state().alarm->id : m_timerCard.state().timer->id);
        focusPasswordField();
      }
    }
    if (m_locked && pressed) {
      if (andromeda != nullptr && andromeda->column.capsuleHit(x, y)) {
        startUnlocking();
      } else {
        noteInput();
      }
      if (andromeda != nullptr && m_mpris != nullptr && m_cards.data().media.has_value()) {
        const LockCards::Media& media = *m_cards.data().media;
        const std::string& bus = media.busName;
        switch (m_cards.hitTest(x, y)) {
        case LockCards::Control::Previous:
          (void)m_mpris->previous(bus);
          break;
        case LockCards::Control::PlayPause:
          (void)m_mpris->playPause(bus);
          break;
        case LockCards::Control::Next:
          (void)m_mpris->next(bus);
          break;
        case LockCards::Control::OpenPlayer:
          if (m_openPlayer) {
            m_openPlayer(bus, media.desktopEntry);
          }
          break;
        case LockCards::Control::None:
          break;
        }
      }
    }
    if (m_locked && pressed && passwordFieldContainsPoint(x, y)) {
      focusPasswordField();
    }
    m_inputDispatcher.pointerButton(x, y, event.button, pressed, event.serial, event.time, event.touch);
    if (m_locked && pressed && passwordFieldContainsPoint(x, y)) {
      focusPasswordField();
      requestRedraw();
    }
    break;
  }
  case PointerEvent::Type::Axis:
    if (event.axis == WL_POINTER_AXIS_VERTICAL_SCROLL
        && m_chrome.scroll(static_cast<float>(event.sx), static_cast<float>(event.sy), static_cast<float>(event.axisValue))) {
      requestLayout();
      break;
    }
    m_inputDispatcher.pointerAxis(
        static_cast<float>(event.sx), static_cast<float>(event.sy), event.axis, event.axisSource, event.axisValue,
        event.axisDiscrete, event.axisValue120, event.axisLines
    );
    break;
  }

  if (m_root.paintDirty() || m_root.layoutDirty()) {
    if (m_root.layoutDirty()) {
      requestLayout();
    } else {
      requestRedraw();
    }
  }
}

void LockSurface::onThemeChanged() {
  requestLayout();
}

void LockSurface::onKeyboardEvent(const KeyboardEvent& event) {
  startRyokuSweep();
  if (m_blackout) {
    return;
  }

  if (m_locked && event.pressed && std::holds_alternative<PowerAlert>(m_power)) {
    // Modal alert: Escape and Enter cancel (Cancel is the default button); other keys do nothing.
    if (event.sym == XKB_KEY_Escape || event.sym == XKB_KEY_Return || event.sym == XKB_KEY_KP_Enter) {
      setPower(PowerIdle{});
    }
    return;
  }
  if (m_locked && event.pressed && event.sym == XKB_KEY_Escape && std::holds_alternative<PowerMenu>(m_power)) {
    setPower(PowerIdle{});
    return;
  }
  if (m_locked && event.pressed && event.sym == XKB_KEY_Escape && m_peopleOpen) {
    closePeople();
    return;
  }
  if (m_locked && event.pressed && !m_powerError.empty()) {
    m_powerError.clear();
    requestLayout();
  }
  if (m_locked && event.pressed) {
    noteInput();
    // A modifier still held from the lock shortcut, or a key's repeat, does not end the greeting; a typed key does.
    if (!event.repeat && !KeySymbol::isModifier(event.sym)) {
      finishIntro();
    }
  }
  if (m_locked
      && event.pressed
      && m_passwordField != nullptr
      && m_inputDispatcher.focusedArea() != m_passwordField->inputArea()) {
    focusPasswordField();
  }
  m_inputDispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
  if (m_root.paintDirty() || m_root.layoutDirty()) {
    if (m_root.layoutDirty()) {
      requestLayout();
    } else {
      requestRedraw();
    }
  }
}

bool LockSurface::onChromeKey(const KeyboardEvent& event) {
  constexpr std::uint32_t kChord = KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super;
  if (!m_locked
      || m_blackout
      || !event.pressed
      || event.preedit
      || (event.modifiers & kChord) != 0
      || !std::holds_alternative<AndromedaScene>(m_scene)
      || std::holds_alternative<PowerAlert>(m_power)
      || std::holds_alternative<PowerChecking>(m_power)) {
    return false;
  }
  const bool focused = m_chrome.focusedArea() != nullptr;
  const AuthChrome::KeyAnswer answer = m_chrome.key(event.sym, event.modifiers);
  if (InputArea* area = m_chrome.focusedArea(); area != nullptr) {
    m_inputDispatcher.setFocus(area);
  } else if (focused) {
    focusPasswordField();
    requestLayout();
  }
  if (answer.result == AuthChrome::KeyResult::Ignored) {
    return false;
  }
  noteInput();
  finishIntro();
  switch (answer.result) {
  case AuthChrome::KeyResult::Used:
    if (answer.hit.target == AuthChrome::Target::Item) {
      if (std::holds_alternative<PowerMenu>(m_power)) {
        setPower(PowerMenu{answer.hit.index});
      } else if (m_peopleOpen) {
        m_peopleHover = answer.hit.index;
      }
    }
    break;
  case AuthChrome::KeyResult::Press:
    // Holding Enter down does not walk through a menu.
    if (!event.repeat && answer.hit.target == AuthChrome::Target::Peek) {
      m_peek.hold(event.key);
    } else if (!event.repeat) {
      pressChrome(answer.hit);
      // The first item is the one that Enter takes next.
      if (std::holds_alternative<PowerMenu>(m_power)) {
        setPower(PowerMenu{0});
      } else if (m_peopleOpen) {
        m_peopleHover = m_chrome.firstPerson();
      }
    }
    break;
  case AuthChrome::KeyResult::Close:
    closeChromeMenus();
    break;
  case AuthChrome::KeyResult::Ignored:
    break;
  }
  requestLayout();
  return true;
}

void LockSurface::handleConfigure(
    void* data, ext_session_lock_surface_v1* lockSurface, std::uint32_t serial, std::uint32_t width,
    std::uint32_t height
) {
  auto* self = static_cast<LockSurface*>(data);
  self->m_receivedConfigure = true;
  if (self->width() != width || self->height() != height) {
    self->invalidateSleepFrame();
  }
  ext_session_lock_surface_v1_ack_configure(lockSurface, serial);
  self->Surface::onConfigure(width, height);
}

bool LockSurface::ensureTransitionCaptureTexture() {
  if (m_transitionCaptureTexture.id != 0) {
    return true;
  }
  if (renderContext() == nullptr
      || !m_desktopCapture.has_value()
      || m_desktopCapture->rgba.empty()
      || m_desktopCapture->width <= 0
      || m_desktopCapture->height <= 0) {
    return false;
  }

  auto& backend = renderContext()->backend();
  if (!backend.makeCurrentNoSurface()) {
    return false;
  }
  const auto& capture = *m_desktopCapture;
  m_transitionCaptureTexture =
      renderContext()->textureManager().loadFromRgba(capture.rgba.data(), capture.width, capture.height, false);
  syncTransitionCover();
  return m_transitionCaptureTexture.id != 0;
}

void LockSurface::layoutCoverOnly(std::uint32_t width, std::uint32_t height) {
  const auto sw = static_cast<float>(width);
  const auto sh = static_cast<float>(height);
  m_root.setSize(sw, sh);
  m_content->setSize(sw, sh);
  m_backgroundLayer->setVisible(false);
  m_widgetLayer->setVisible(false);
  m_loginPanel->setVisible(false);
  m_authPanel->setVisible(false);
  layoutTransitionCover();
  syncTransitionCover();
}

void LockSurface::layoutTransitionCover() {
  if (m_transitionCover == nullptr) {
    return;
  }
  const auto sw = static_cast<float>(width());
  const auto sh = static_cast<float>(height());
  m_transitionCover->setPosition(0.0F, 0.0F);
  m_transitionCover->setSize(sw, sh);
  m_transitionParams.aspectRatio = sh > 0.0F ? sw / sh : 1.0F;
}

void LockSurface::syncTransitionCover() {
  if (m_transitionCover == nullptr) {
    return;
  }

  const bool visible = m_transitionCaptureTexture.id != 0
      && m_transitionPhase != TransitionPhase::Disabled
      && m_transitionPhase != TransitionPhase::EnterEndpoint
      && m_transitionPhase != TransitionPhase::Stable;
  m_transitionCover->setVisible(visible);
  m_transitionCover->setTexture(m_transitionCaptureTexture.id);
  syncClockShown();
  if (!visible) {
    return;
  }
  m_transitionCover->setTransition(m_transition, m_transitionProgress, m_transitionParams);
}

// The compositor draws a glass clock over the whole surface, so over the desktop's copy too: it comes once most of that
// is gone. Digits in ink come with the picture.
void LockSurface::syncClockShown() {
  constexpr float kMostGone = 0.6F;
  auto* andromeda = std::get_if<AndromedaScene>(&m_scene);
  if (andromeda == nullptr) {
    return;
  }
  const bool glass = m_config != nullptr && lockscreenSettings(m_config->config()).clockMaterial == "glass";
  const bool covered = glass && m_transitionCover->visible() && m_transitionProgress < kMostGone;
  andromeda->column.setClockWaiting(m_clockUnplaced || covered);
}

void LockSurface::cancelTransitionAnimation() {
  if (const auto animation = std::exchange(m_transitionAnimation, 0); animation != 0) {
    m_animations.cancel(animation);
  }
}

void LockSurface::beginEnterAnimation() {
  if (m_transitionPhase != TransitionPhase::Ready) {
    return;
  }

  cancelTransitionAnimation();
  m_transitionPhase = TransitionPhase::Entering;
  m_transitionProgress = 0.0F;
  syncTransitionCover();
  // Timer: the shader transition runs for its full duration.
  m_transitionAnimation = m_animations.animateTimer(
      0.0F, 1.0F, kLockTransitionDurationMs, Easing::EaseInOutCubic,
      [this](float progress) {
        m_transitionProgress = progress;
        syncTransitionCover();
      },
      [this] {
        m_transitionAnimation = 0;
        m_transitionProgress = 1.0F;
        m_transitionPhase = TransitionPhase::EnterEndpoint;
        syncTransitionCover();
        requestRedraw();
        notifyTransitionStateChanged();
      },
      this
  );
  requestRedraw();
}

void LockSurface::notifyTransitionStateChanged() {
  if (m_introAfterEnter.any() && !enterTransitionShowing()) {
    const LockIntro intro = std::exchange(m_introAfterEnter, {});
    // An unlock that ends the transition drops the waiting play.
    if (m_locked
        && m_transitionPhase != TransitionPhase::Exiting
        && m_transitionPhase != TransitionPhase::ExitComplete) {
      startIntro(intro);
    }
  }
  if (m_transitionCallback) {
    m_transitionCallback();
  }
}

void LockSurface::prepareFrame(bool needsUpdate, bool needsLayout) {
  auto* context = renderContext();
  if (context == nullptr || width() == 0 || height() == 0) {
    return;
  }

  context->makeCurrent(renderTarget());
  Renderer& renderer = renderTarget().renderer();

  if (m_transitionPhase == TransitionPhase::Cover) {
    if (ensureTransitionCaptureTexture()) {
      UiPhaseScope layoutPhase(UiPhase::Layout);
      layoutCoverOnly(width(), height());
      return;
    }
    m_transitionPhase = TransitionPhase::Disabled;
    m_transitionProgress = 1.0F;
    syncTransitionCover();
    notifyTransitionStateChanged();
  }

  if (m_widgetsHost != nullptr) {
    m_widgetsHost->prepareFrame(*this, needsUpdate, needsLayout);
  }

  if (needsUpdate) {
    UiPhaseScope updatePhase(UiPhase::Update);
    updateCopy();
    syncRegularExtras(renderer);
    m_phoneRow.sync(m_mpris);
  }

  if (needsUpdate || needsLayout) {
    UiPhaseScope layoutPhase(UiPhase::Layout);
    layoutScene(width(), height());
  }
}

void LockSurface::layoutScene(std::uint32_t width, std::uint32_t height) {
  if (renderContext() == nullptr) {
    return;
  }
  Renderer& renderer = renderTarget().renderer();

  const auto sw = static_cast<float>(width);
  const auto sh = static_cast<float>(height);

  if (m_blackout) {
    m_root.setSize(sw, sh);
    m_content->setSize(sw, sh);
    m_backgroundLayer->setVisible(true);
    m_backgroundLayer->setPosition(0.0F, 0.0F);
    m_backgroundLayer->setSize(sw, sh);
    m_wallpaper->setVisible(false);
    m_tintOverlay->setVisible(false);
    m_backdrop->setPosition(0.0F, 0.0F);
    m_backdrop->setSize(sw, sh);
    m_backdrop->setVisible(true);
    m_backdrop->setStyle(
        RoundedRectStyle{
            .fill = rgba(0.0F, 0.0F, 0.0F, 1.0F),
            .fillMode = FillMode::Solid,
        }
    );
    m_widgetLayer->setVisible(false);
    m_loginPanel->setVisible(false);
    m_passwordField->setVisible(false);
    if (m_passwordRevealButton != nullptr) {
      m_passwordRevealButton->setVisible(false);
    }
    m_loginButton->setVisible(false);
    if (m_infoRow != nullptr) {
      m_infoRow->setVisible(false);
    }
    if (m_sessionRow != nullptr) {
      m_sessionRow->setVisible(false);
    }
    if (m_layoutChip != nullptr) {
      m_layoutChip->setVisible(false);
    }
    if (m_authPanel != nullptr) {
      m_authPanel->setVisible(false);
    }
    m_phoneRow.layout(renderer, sw, sh, false);
    layoutTransitionCover();
    syncTransitionCover();
    return;
  }

  Color colour;
  // The Picture layout keeps its picture: nothing is blurred.
  const bool restsSharp = m_blurIntensity > 0.0F
      && authLayout() != AuthLayout::Picture
      && !m_liveWallpaper
      && !m_wallpaperPath.empty()
      && !parseColorWallpaperPath(m_wallpaperPath, colour)
      && std::holds_alternative<AndromedaScene>(m_scene);
  if (restsSharp != m_restsSharp) {
    m_restsSharp = restsSharp;
    m_wallpaperDirty = true;
  }
  // The copy first: the picture waits for it, so it is there before the first key.
  syncBlurredCopy();
  applyWallpaperTexture();
  m_live->show(m_wallpaperLease.texture().valid() ? m_shownWallpaperPath : std::string{}, m_wallpaperFillMode);

  m_backgroundLayer->setVisible(true);
  m_widgetLayer->setVisible(true);
  const bool loginVisible = isLoginBoxEnabled();
  const lockscreen_login_box::LoginBoxStyle loginStyle = resolveLoginStyle();
  m_loginPanel->setVisible(loginVisible);
  m_loginContentRow->setVisible(loginVisible);
  m_passwordField->setVisible(loginVisible);
  if (m_passwordRevealButton != nullptr) {
    const bool showReveal = loginVisible && loginStyle.showPasswordReveal;
    m_passwordRevealButton->setVisible(showReveal);
    if (!showReveal) {
      m_passwordField->setPasswordRevealed(false);
      m_passwordRevealButton->setGlyph("eye");
    }
  }
  m_loginButton->setVisible(loginVisible && loginStyle.showLoginButton);

  const bool regular = loginVisible && loginStyle.layout == lockscreen_login_box::LayoutMode::Regular;
  ensureLayoutChipInPasswordRow();
  if (regular && loginStyle.showSessionButtons) {
    rebuildSessionButtons();
  }
  const bool showSession = regular && loginStyle.showSessionButtons && !m_sessionButtons.empty();
  const bool showInfoConfigured = regular && lockscreen_login_box::styleShowsInfoExtras(loginStyle);
  float panelHeight = lockscreen_login_box::defaultPanelHeight(loginStyle.layout, showSession, showInfoConfigured);
  float panelWidth = lockscreen_login_box::defaultPanelWidth(sw, loginStyle.layout);
  float panelX = std::round((sw - panelWidth) * 0.5F);
  float panelY = std::max(Style::spaceLg, sh - panelHeight - 84.0F);
  if (m_config != nullptr) {
    if (const DesktopWidgetState* loginBox = lockscreen_login_box::findForOutput(
            m_config->config().features.get<LockscreenWidgetsConfig>().widgets, m_connection.outputs(), m_outputKey
        );
        loginBox != nullptr) {
      float cx = loginBox->cx;
      float cy = loginBox->cy;
      // Fit height to visible chrome so disabling media/weather/sessions does not leave empty panel space.
      panelHeight = lockscreen_login_box::defaultPanelHeight(loginStyle.layout, showSession, showInfoConfigured);
      panelWidth = lockscreen_login_box::resolvePanelWidth(sw, loginBox->boxWidth, loginStyle.layout);
      panelX = cx - panelWidth * 0.5F;
      panelY = cy - panelHeight * 0.5F;
    }
  }

  panelX = util::clampOrdered(panelX, Style::spaceLg, sw - panelWidth - Style::spaceLg);
  panelY = util::clampOrdered(panelY, Style::spaceLg, sh - panelHeight - Style::spaceLg);

  m_root.setSize(sw, sh);
  m_content->setSize(sw, sh);

  m_backgroundLayer->setPosition(0.0F, 0.0F);
  m_backgroundLayer->setSize(sw, sh);

  m_wallpaper->setPosition(0.0F, 0.0F);
  m_wallpaper->setSize(sw, sh);
  m_wallpaper->setFillMode(m_wallpaperFillMode);
  m_wallpaper->setFillColor(m_wallpaperFillColor);

  m_backdrop->setPosition(0.0F, 0.0F);
  m_backdrop->setSize(sw, sh);
  m_backdrop->setStyle(
      RoundedRectStyle{
          .fill = m_wallpaperFillColor,
          .fillMode = FillMode::Solid,
      }
  );
  layoutSaver(renderer, sw, sh);
  applyBackdrop();

  if (m_tintOverlay != nullptr) {
    m_tintOverlay->setPosition(0.0F, 0.0F);
    m_tintOverlay->setSize(sw, sh);
    const float tintIntensity = m_tintIntensity;
    const bool showTint = tintIntensity > 0.0F;
    m_tintOverlay->setVisible(showTint);
    if (showTint) {
      m_tintOverlay->setStyle(
          RoundedRectStyle{
              .fill = colorForRole(ColorRole::SolidRegular, tintIntensity),
              .fillMode = FillMode::Solid,
          }
      );
    }
  }

  m_loginPanel->setFill(loginStyle.panelFill);
  m_loginPanel->setBorder(colorForRole(ColorRole::Stroke, loginStyle.panelOpacity), Style::borderWidth);
  m_loginPanel->setRadius(Style::scaledRadius(loginStyle.panelRadius));
  m_loginPanel->setSoftness(1.0F);
  m_loginPanel->setClipChildren(true);

  const float contentWidth = std::max(0.0F, panelWidth - 2.0F * Style::spaceLg);

  m_loginPanel->setJustify(regular ? FlexJustify::Start : FlexJustify::Center);

  const bool mediaReady = m_mpris != nullptr && m_mpris->activePlayer().has_value();
  const bool weatherReady = m_weather != nullptr && m_weather->enabled() && m_weather->hasData();
  const auto extras = lockscreen_login_box::resolveInfoExtrasVisibility(regular, loginStyle, mediaReady, weatherReady);
  const bool showMedia = extras.showMedia;
  const bool showWeather = extras.showWeather;
  const bool showInfoExtras = showMedia || showWeather;
  const bool weatherAlone = showWeather && !showMedia;
  const bool mediaAlone = showMedia && !showWeather;
  const float mediaBudget = lockscreen_login_box::infoExtraBudget(contentWidth, showMedia, showWeather);
  const float weatherBudget = lockscreen_login_box::infoExtraBudget(contentWidth, showWeather, showMedia);
  const int maxForecastDays = weatherAlone ? kForecastDayCountAlone : kForecastDayCountPaired;
  // Placeholder until fonts/glyphs are scaled below; recomputed after contentScale.
  int forecastDaysFit = 0;
  const bool showLayoutChip =
      loginVisible && loginStyle.showKeyboardLayout && m_layoutChip != nullptr && m_layoutChip->visible();

  const lockscreen_login_box::RegularRowHeights rows = regular
      ? lockscreen_login_box::regularRowHeights(panelHeight, showSession, showInfoExtras)
      : lockscreen_login_box::RegularRowHeights{};
  const float contentScale = regular ? rows.scale : 1.0F;
  m_regularContentScale = contentScale;
  const float captionSize = Style::fontSizeCaption * contentScale;
  const float bodySize = Style::fontSizeBody * contentScale;
  const float mediaArtSize = kMediaArtSize * contentScale;
  const float weatherGlyphSize = kWeatherGlyphSize * contentScale;
  const float forecastGlyphSize = kForecastGlyphSize * contentScale;
  const float sessionGlyphSize = 16.0F * contentScale;

  forecastDaysFit = showWeather
      ? fitForecastDays(renderer, weatherBudget, weatherGlyphSize, forecastGlyphSize, captionSize, maxForecastDays)
      : 0;
  const bool showForecast = forecastDaysFit > 0;
  const float forecastWidth =
      showForecast ? forecastBlockWidth(renderer, forecastDaysFit, forecastGlyphSize, captionSize) : 0.0F;

  if (m_mediaArt != nullptr) {
    m_mediaArt->setSize(mediaArtSize, mediaArtSize);
    m_mediaArt->setRadius(mediaArtSize * 0.5F);
  }
  if (m_mediaFallbackGlyph != nullptr) {
    m_mediaFallbackGlyph->setGlyphSize(18.0F * contentScale);
  }
  if (m_mediaTitle != nullptr) {
    m_mediaTitle->setFontSize(bodySize);
  }
  if (m_mediaArtist != nullptr) {
    m_mediaArtist->setFontSize(captionSize);
  }
  if (m_mediaBlock != nullptr) {
    m_mediaBlock->setVisible(showMedia);
    m_mediaBlock->setMaxWidth(mediaBudget);
    m_mediaBlock->setFlexGrow(showMedia ? 1.0F : 0.0F);
    m_mediaBlock->setJustify(mediaAlone ? FlexJustify::Center : FlexJustify::Start);
  }
  if (m_weatherBlock != nullptr) {
    m_weatherBlock->setVisible(showWeather);
    m_weatherBlock->setMaxWidth(weatherBudget);
    m_weatherBlock->setFlexGrow(showWeather ? 1.0F : 0.0F);
    m_weatherBlock->setJustify(weatherAlone ? FlexJustify::Center : FlexJustify::End);
  }
  if (m_forecastRow != nullptr) {
    m_forecastRow->setVisible(showForecast);
  }
  for (std::size_t i = 0; i < m_forecastColumns.size(); ++i) {
    auto& column = m_forecastColumns[i];
    if (column.column == nullptr) {
      continue;
    }
    if (!showForecast || i >= static_cast<std::size_t>(forecastDaysFit)) {
      column.column->setVisible(false);
      continue;
    }
    // Re-show columns that sync filled but a prior narrower layout hid.
    if (column.day != nullptr && !column.day->text().empty()) {
      column.column->setVisible(true);
    }
  }
  if (m_weatherGlyph != nullptr) {
    m_weatherGlyph->setGlyphSize(weatherGlyphSize);
  }
  if (m_weatherTemp != nullptr) {
    m_weatherTemp->setFontSize(bodySize);
  }
  if (m_weatherMeta != nullptr) {
    m_weatherMeta->setFontSize(captionSize);
  }
  for (auto& column : m_forecastColumns) {
    if (column.day != nullptr) {
      column.day->setFontSize(captionSize);
    }
    if (column.glyph != nullptr) {
      column.glyph->setGlyphSize(forecastGlyphSize);
    }
    if (column.temps != nullptr) {
      column.temps->setFontSize(captionSize);
    }
  }

  const float mediaTextMax = std::max(48.0F, mediaBudget - mediaArtSize - Style::spaceSm);
  if (m_mediaTitle != nullptr) {
    m_mediaTitle->setMaxWidth(mediaTextMax);
    m_mediaTitle->setEllipsize(TextEllipsize::End);
    m_mediaTitle->setAutoScroll(false);
  }
  if (m_mediaArtist != nullptr) {
    m_mediaArtist->setMaxWidth(mediaTextMax);
    m_mediaArtist->setEllipsize(TextEllipsize::End);
  }

  // Reserve measured forecast width so current weather + forecast never overflow the half-row.
  const float weatherTextMax = showForecast
      ? std::max(
            kWeatherCurrentMinText, weatherBudget - weatherGlyphSize - Style::spaceSm - Style::spaceMd - forecastWidth
        )
      : std::max(kWeatherCurrentMinText, weatherBudget - weatherGlyphSize - Style::spaceSm);
  if (m_weatherTemp != nullptr) {
    m_weatherTemp->setMaxWidth(weatherTextMax);
    m_weatherTemp->setEllipsize(TextEllipsize::End);
  }
  if (m_weatherMeta != nullptr) {
    m_weatherMeta->setMaxWidth(weatherTextMax);
    m_weatherMeta->setEllipsize(TextEllipsize::End);
    m_weatherMeta->setVisible(showWeather && weatherBudget >= 160.0F && !m_weatherMeta->text().empty());
  }

  // Scale info / status / password / session by the same factor so extra panel
  // height is shared, not absorbed only by session buttons.
  if (m_infoRow != nullptr) {
    m_infoRow->setVisible(regular && showInfoExtras);
    m_infoRow->setMaxWidth(contentWidth);
    m_infoRow->setMinHeight(regular && showInfoExtras ? rows.info : 0.0F);
    m_infoRow->setMaxHeight(regular && showInfoExtras ? rows.info : 0.0F);
    m_infoRow->setFlexGrow(0.0F);
    m_infoRow->setJustify((mediaAlone || weatherAlone) ? FlexJustify::Center : FlexJustify::Start);
  }

  const float controlHeight = regular ? rows.password : Style::controlHeight;
  m_loginContentRow->setMinHeight(controlHeight);
  m_loginContentRow->setMaxHeight(controlHeight);
  m_loginContentRow->setMaxWidth(contentWidth);
  m_loginContentRow->setFlexGrow(0.0F);

  if (m_sessionRow != nullptr) {
    m_sessionRow->setVisible(showSession);
    m_sessionRow->setMaxWidth(contentWidth);
    m_sessionRow->setMinHeight(showSession ? rows.session : 0.0F);
    m_sessionRow->setMaxHeight(showSession ? rows.session : 0.0F);
    m_sessionRow->setFlexGrow(0.0F);
    if (showSession) {
      const float gaps = Style::spaceSm * static_cast<float>(std::max<std::size_t>(1, m_sessionButtons.size()) - 1);
      const float buttonMaxWidth = m_sessionButtons.empty()
          ? contentWidth
          : std::max(48.0F, (contentWidth - gaps) / static_cast<float>(m_sessionButtons.size()));
      for (Button* button : m_sessionButtons) {
        if (button == nullptr) {
          continue;
        }
        button->setMaxWidth(buttonMaxWidth);
        button->setMinHeight(0.0F);
        button->setMaxHeight(0.0F);
        button->setFillHeight(true);
        button->setGlyphSize(sessionGlyphSize);
        button->setFontSize(captionSize);
        button->setRadius(Style::scaledRadius(loginStyle.inputRadius));
      }
    }
  }

  if (showLayoutChip) {
    m_layoutChip->setRadius(Style::scaledRadius(loginStyle.inputRadius));
    m_layoutChip->setMaxWidth(kLayoutChipMaxWidth);
    m_layoutChip->setFontSize(captionSize);
    m_layoutChip->setGlyphSize(captionSize);
    m_layoutChip->setMinHeight(controlHeight);
    m_layoutChip->setMaxHeight(controlHeight);
  }

  m_passwordField->setSurfaceOpacity(loginStyle.inputOpacity);
  m_passwordField->setFrameRadius(loginStyle.inputRadius);
  m_passwordField->setTextAlign(loginStyle.centerPasswordText ? TextAlign::Center : TextAlign::Start);
  m_passwordField->setControlHeight(controlHeight);
  m_passwordField->setFontSize(bodySize);

  const bool showLoginButton = loginVisible && loginStyle.showLoginButton;
  m_loginButton->setVisible(showLoginButton);
  if (showLoginButton) {
    m_loginButton->setRadius(Style::scaledRadius(loginStyle.inputRadius));
    m_loginButton->setSize(controlHeight, controlHeight);
    m_loginButton->setGlyphSize(sessionGlyphSize);
  }

  if (m_passwordRevealButton != nullptr) {
    m_passwordRevealButton->setRadius(Style::scaledRadius(loginStyle.inputRadius));
    m_passwordRevealButton->setSize(controlHeight, controlHeight);
    m_passwordRevealButton->setGlyphSize(sessionGlyphSize);
  }

  m_loginPanel->arrange(renderer, LayoutRect{panelX, panelY, panelWidth, panelHeight});

  // Auth panel: sibling above/below the login box (flips below when near the top edge).
  if (m_authPanel != nullptr && m_authLabel != nullptr) {
    bool statusError = false;
    const std::string authText = resolveStatusText(loginStyle, statusError);
    const bool showAuth = m_locked && !m_blackout && loginVisible && !authText.empty();
    m_authPanel->setVisible(showAuth);
    m_authLabel->setVisible(showAuth);
    if (showAuth) {
      m_authLabel->setText(authText);
      m_authLabel->setColor(colorSpecFromRole(statusError ? ColorRole::DangerText : ColorRole::Label2));
      const float authFontSize = captionSize + (regular ? contentScale : 1.0F);
      m_authLabel->setFontSize(authFontSize);
      m_authLabel->setEllipsize(TextEllipsize::End);

      const float authPadV = Style::spaceMd * (regular ? contentScale : 1.0F);
      const float authPadH = Style::spaceMd * (regular ? contentScale : 1.0F);
      const float authW = panelWidth;
      const float authH = authPadV * 2.0F + authFontSize;
      const float labelMaxW = std::max(0.0F, authW - authPadH * 2.0F);

      m_authPanel->setPadding(authPadV, authPadH);
      m_authPanel->setFill(loginStyle.panelFill);
      m_authPanel->setBorder(colorForRole(ColorRole::Stroke, loginStyle.panelOpacity), Style::borderWidth);
      m_authPanel->setRadius(Style::scaledRadius(loginStyle.panelRadius));
      m_authPanel->setSoftness(1.0F);
      m_authPanel->setMinWidth(authW);
      m_authPanel->setMaxWidth(authW);
      m_authPanel->setMinHeight(authH);
      m_authPanel->setMaxHeight(authH);
      m_authLabel->setMaxWidth(labelMaxW);

      const float authGap = Style::spaceSm;
      const float authX = panelX;
      const float authYAbove = panelY - authGap - authH;
      const float authYBelow = panelY + panelHeight + authGap;
      const float authY = (authYAbove >= Style::spaceLg) ? authYAbove : authYBelow;
      m_authPanel->arrange(renderer, LayoutRect{authX, authY, authW, authH});
    }
  }
  if (auto* ryoku = std::get_if<RyokuScene>(&m_scene)) {
    layoutRyoku(*ryoku, renderer, sw, sh, loginStyle);
  } else {
    layoutAndromeda(std::get<AndromedaScene>(m_scene), renderer, sw, sh);
  }
  // Andromeda shows the phone in its cards; the corner row stays for Ryoku.
  m_phoneRow.layout(renderer, sw, sh, m_locked && std::holds_alternative<RyokuScene>(m_scene));
  layoutTransitionCover();
  syncTransitionCover();
}

// Ryoku replaces the chrome: the stock layers hide and the login panel stays laid out but draws nothing, so the
// password field keeps focus and input while Ryoku's column shows the mask.
void LockSurface::layoutRyoku(
    RyokuScene& ryoku, Renderer& renderer, float sw, float sh, const lockscreen_login_box::LoginBoxStyle& style
) {
  m_backgroundLayer->setVisible(false);
  m_widgetLayer->setVisible(false);
  m_loginPanel->setOpacity(0.0F);
  m_passwordField->setCaretShown(false);
  if (m_authPanel != nullptr) {
    m_authPanel->setVisible(false);
  }

  bool statusError = false;
  std::string status = resolveStatusText(style, statusError);
  if (m_authenticating) {
    status = i18n::tr("lockscreen.ryoku.checking");
  }
  const bool idle = status.empty() || status == i18n::tr("lockscreen.ready");
  const std::string idleHint = i18n::tr(m_authExtras.face ? "lockscreen.ryoku.look" : "lockscreen.ryoku.type");
  ryoku.scene.setUser(m_user);
  ryoku.scene.setHint(idle ? idleHint : status, statusError, !statusError && m_password.empty() && !m_authenticating);
  if (statusError && !ryoku.shownError) {
    ryoku.scene.playRejected();
  }
  ryoku.shownError = statusError;
  ryoku.scene.setPasswordLength(m_password.size());

  std::vector<RyokuAuthScene::Action> actions;
  if (m_sessionActions != nullptr) {
    for (const auto& cfg : resolveSessionActions()) {
      const std::string label =
          cfg.label.has_value() && !cfg.label->empty() ? *cfg.label : i18n::tr(session_action::labelKey(cfg.action));
      actions.push_back({label, [this, cfg]() { invokeSessionAction(cfg); }});
    }
  }
  ryoku.scene.setActions(std::move(actions));
  ryoku.scene.layout(renderer, sw, sh);
}

// Andromeda keeps the real password field laid out but invisible (as Ryoku does), so it keeps focus and input,
// and draws rulebook 9.15's auth column instead of the old login panel.
void LockSurface::layoutSaver(Renderer& renderer, float sw, float sh) {
  if (!m_saver->wanted() && m_saver->shown() <= 0.0F) {
    return;
  }
  AuthColumn::State clock;
  if (m_config != nullptr) {
    const auto& lock = lockscreenSettings(m_config->config());
    fillAuthClock(
        clock, lockClockOptions(lock, formatIs24Hour(localeSettings(m_config->config()).timeFormat)),
        m_clockGradientFrom, m_clockGradientTo
    );
  }
  const float scale = m_config != nullptr ? accessibilitySettings(m_config->config()).uiScale : 1.0F;
  ClockPlacement place;
  if (const auto* andromeda = std::get_if<AndromedaScene>(&m_scene)) {
    place = andromeda->column.clockPlacement();
  } else {
    const float size = 96.0F * scale;
    const float top = std::round(sh * 0.16F);
    place = {
        .x = sw * 0.5F,
        .y = top,
        .size = size,
        .lines = std::max<int>(1, static_cast<int>(clock.clockLines.size())),
        .scale = scale,
        .dateY = top - Tokens::typeTitle3.line * scale - 8.0F * scale,
        .dateLine = Tokens::typeTitle3.line * scale,
        .dateSize = Tokens::typeTitle3.size * scale
    };
  }
  m_saver->layout(renderer, sw, sh, m_wallpaperFillMode, m_wallpaperFillColor, clock, place);
}

void LockSurface::layoutAndromeda(AndromedaScene& andromeda, Renderer& renderer, float sw, float sh) {
  m_loginPanel->setOpacity(0.0F);
  m_passwordField->setCaretShown(false);
  // The editor keeps the widgets off the auth area.
  m_widgetLayer->setVisible(m_config != nullptr && showsPlacedWidgets(lockscreenSettings(m_config->config())));
  if (m_authPanel != nullptr) {
    m_authPanel->setVisible(false);
  }
  const bool visible = m_locked && !m_blackout;
  AuthColumn::State state;
  if (visible) {
    const auto& lock = m_config != nullptr ? lockscreenSettings(m_config->config()) : LockscreenConfig{};
    const bool typing = !m_password.empty();
    state.user = m_user;
    state.login = m_user;
    if (!m_plain) {
      state.avatarPath = accountPicturePath(m_user, std::getenv("HOME") != nullptr ? std::getenv("HOME") : "");
    }
    state.passwordLength = m_password.size();
    state.ownerMessage = lock.ownerMessage;
    state.placeholder = m_authExtras.prompt.empty() ? i18n::tr("lockscreen.password-placeholder") : m_authExtras.prompt;
    // Under the field: a status, else a way in that is off for this lock, else the ways in that are set up.
    const lock_prompt::Hint hint = lock_prompt::columnHint(promptInput(), translateKey);
    state.hint = hint.text;
    state.hintError = hint.error;
    // The unlock glyphs show only the ways in that are set up: a laptop with a reader and no face sees fingerprint
    // alone.
    state.face = {
        .shown = m_authExtras.face,
        .activity = m_authExtras.faceActivity,
        .misses = m_authExtras.faceMisses,
    };
    state.fingerprint = {
        .shown = m_authExtras.fingerprint,
        .activity = m_authExtras.fingerprintActivity,
        .misses = m_authExtras.fingerprintMisses,
    };
    if (m_authenticating) {
      state.trailing = AuthColumn::Trailing::Checking;
      state.hint.clear();
    } else if (typing) {
      state.trailing = AuthColumn::Trailing::Go;
    } else if (m_authExtras.face || m_authExtras.fingerprint) {
      state.trailing = AuthColumn::Trailing::Methods;
    }
    // The Picture layout has it all in its row (fillChromeRow).
    if (authLayout() != AuthLayout::Picture) {
      state.status = m_statusIsland;
      state.status.layoutLabel = m_hasMultipleLayouts ? m_layoutLabel : std::string{};
    }
    state.glanceHint = i18n::tr(
        !m_authExtras.face             ? "lockscreen.glance-hint"
        : m_authExtras.faceOnRequest ? "lockscreen.glance-hint-face-request"
                                     : "lockscreen.glance-hint-face"
    );
    fillAuthClock(state, lockClockOptions(lock, formatIs24Hour(localeSettings(m_config->config()).timeFormat)), m_clockGradientFrom, m_clockGradientTo);
    fillAuthGreeting(
        state, lockGreetingOptions(lock, m_greetingPlay, m_introHeld.greeting || m_introAfterEnter.greeting)
    );
    fillAuthLogo(state, lockLogoOptions(lock, m_logoPlay, m_introHeld.logo || m_introAfterEnter.logo));
    fillLockEye(state, lock, m_eyeArrivals);
    // Typing (on any display) ends a playing greeting and logo at once.
    if (typing) {
      andromeda.column.finishIntro();
    }
    // A lock from the phone gets the card above the account, and so does the plain lock screen. Every other reason the
    // readers are off is said once, on the line under the password field (lock_prompt::offHint).
    if (m_authExtras.passwordReason == PasswordRequirement::Reason::Phone) {
      state.reasonTitle = i18n::tr("lockscreen.phone-lock.title");
      state.reasonBody = i18n::tr("lockscreen.phone-lock.body");
    } else if (m_plain) {
      state.reasonGlyph = "lock";
      state.reasonTitle = i18n::tr("lockscreen.plain.title");
      state.reasonBody = i18n::tr("lockscreen.plain.body");
    }
  }
  const bool shake = visible && m_error && m_authExtras.rejected && !andromeda.shownError;
  andromeda.shownError = m_error;
  const float scale = m_config != nullptr ? accessibilitySettings(m_config->config()).uiScale : 1.0F;
  LockCards::Data cards;
  if (visible) {
    cards = collectLockCards(m_mpris, m_link, m_notices);
    if (cards.media.has_value() && !cards.media->artUrl.empty()) {
      cards.media->artPath = mpris::resolveArtworkSource(
          m_httpClient, m_pendingArtDownloads, cards.media->artUrl, [this] { requestLayout(); }, m_aliveGuard
      );
    }
  }
  cards.charging = visible ? m_statusIsland.chargingText : std::string{};
  // The row is hidden at rest, so a low battery says so where the time is.
  cards.batteryLow = visible && authLayout() == AuthLayout::Picture ? m_statusIsland.batteryLow : std::string{};
  if (visible && m_config != nullptr) {
    fillLockWidgetData(cards, lockscreenSettings(m_config->config()), m_weather, m_statusIsland);
  }
  m_cards.setData(std::move(cards));
  // What takes the reason card's place above the account leaves the reason on the line under the field.
  const auto reasonToHint = [this, &state] {
    lock_prompt::moveReasonToHint(state, !m_password.empty(), [](std::string_view first, std::string_view second) {
      return i18n::tr("lockscreen.reason-hint", "reason", first, "text", second);
    });
  };
  // A ringing phone call (rulebook 9.15 call card); it takes the reason card's place.
  LockCallCard::State call;
  const auto appCalls = visible && m_timers.calls ? m_timers.calls() : std::vector<LockCall>{};
  if (visible && m_link != nullptr) {
    const auto rings = [&appCalls](const LinkCallStatus& phone) {
      return phone.ringing && std::ranges::none_of(appCalls, [&phone](const LockCall& here) {
        return sameCall(phone.app, phone.caller, here.app, here.caller);
      });
    };
    if (const auto active = m_link->activeCall(); active.has_value() && rings(*active)) {
      const bool content = m_config != nullptr && lockscreenSettings(m_config->config()).notificationContent == "shown";
      call.deviceId = active->deviceId;
      call.title = content && !active->caller.empty() ? active->caller : i18n::tr("lockscreen.call.incoming");
      call.detail = active->device;
      call.declinePending = m_declinePending == active->deviceId;
    }
  }
  // A call in an app of this computer; another one on the phone goes before it.
  if (call.deviceId.empty() && !appCalls.empty()) {
    const bool content = m_config != nullptr && lockscreenSettings(m_config->config()).notificationContent == "shown";
    const LockCall& rings = appCalls.front();
    call.appCall = rings.id;
    call.title = content && !rings.caller.empty() ? rings.caller : i18n::tr("lockscreen.call.incoming");
    call.detail = rings.app;
    call.declines = rings.declines;
    call.declinePending = m_appCallPending == std::pair{rings.id, false};
    call.answerPending = m_appCallPending == std::pair{rings.id, true};
  }
  if (!call.rings()) {
    m_declinePending.clear();
    m_appCallPending = {};
  } else {
    if ((call.declinePending || call.answerPending) && !state.hintError && m_powerError.empty()) {
      state.hint = i18n::tr(call.answerPending ? "lockscreen.call.answer-pending" : "lockscreen.call.decline-pending");
    }
    reasonToHint();
  }
  // The user's alarms and timers. What rings takes the reason card's place, an alarm first; a timer that counts leaves it.
  // A call goes before them.
  LockTimerCard::State timer;
  if (visible && m_timers.list && !call.rings()) {
    if (const auto alarms = m_timers.alarms ? m_timers.alarms() : std::vector<LockAlarm>{}; !alarms.empty()) {
      timer.alarm = alarms.front();
      reasonToHint();
    } else if (const auto timers = m_timers.list(); !timers.empty()) {
      const bool ended = timers.front().state == countdown::State::Done;
      if (ended || state.reasonTitle.empty()) {
        timer.timer = timers.front();
        timer.more = timers.size() - 1;
      }
      if (ended) {
        reasonToHint();
      }
    }
    if (m_config != nullptr) {
      timer.showName = lockscreenSettings(m_config->config()).notificationContent == "shown";
      timer.timeFormat = localeSettings(m_config->config()).timeFormat;
    }
  }
  m_timerCard.setState(std::move(timer));
  if (visible && !m_powerError.empty()) {
    state.hint = m_powerError;
    state.hintError = true;
  }
  AuthPlacementInput input{
      .layout = authLayout(),
      .sw = sw,
      .sh = sh,
      .scale = scale,
      // Minimal hides the island until the pointer moves; a low battery shows it at once.
      .pointerMoved = m_pointerMoved || !m_statusIsland.batteryLow.empty(),
      .greeting = !state.greetingText.empty(),
      .logo = state.logo,
      .reasonCard = !state.reasonTitle.empty(),
      .callBlock = !call.rings() ? m_timerCard.blockHeight() : LockCallCard::kBlockHeight,
  };
  configureKeyboard();
  const float keyboardTop = visible ? m_keyboard.top(sw, sh, scale) : 0.0F;
  input.keyboardTop = keyboardTop;
  if (m_config != nullptr) {
    input.clockSize = clockSizeFor(lockscreenSettings(m_config->config()).clockSize);
    input.clockFill = clockFillsSpace(lockscreenSettings(m_config->config()).clockSize);
  }
  input.clockLines = std::max<int>(1, static_cast<int>(state.clockLines.size()));
  input.ownerMessage = !state.ownerMessage.empty();
  m_cards.fillPlacementInput(input);
  const bool picture = visible && input.layout == AuthLayout::Picture;
  // The first picture is still being read: its clock's place comes with it, and none is looked for without it.
  const bool pictureComing = m_shownWallpaperPath.empty() && !m_pendingWallpaperLease.empty();
  if (picture && !pictureComing) {
    const LockscreenConfig& lock = lockscreenSettings(m_config->config());
    input.spot = m_clockPlacer.spot(
        renderer, state, lockClockOptions(lock, formatIs24Hour(localeSettings(m_config->config()).timeFormat)),
        {.backdrop = clockBackdrop(sw, sh),
         .luma = wallpaperLuma(sw, sh),
         .sw = sw,
         .sh = sh,
         .scale = scale,
         .size = input.clockSize * scale,
         .at = clockPlaceFor(lock.clockPlace),
         .reasonCard = input.reasonCard,
         .depth = lock.clockDepth}
    );
  }
  m_columnTells = picture && (input.reasonCard || (state.hintError && !state.hint.empty()));
  AuthPlacement place = placeAuth(input);
  if (place.columnRests) {
    place.footShade = pictureFootShade(place, wallpaperLuma(sw, sh), sw, sh, scale);
  }
  andromeda.column.setCardOver(
      place.columnRests && input.callBlock > 0.0F
          ? AuthRect{place.columnCx - 200.0F * scale, place.cardBottom - input.callBlock * scale, 400.0F * scale,
                     input.callBlock * scale}
          : AuthRect{}
  );
  state.peek = place.chrome && m_sessionActions != nullptr;
  andromeda.column.setState(std::move(state));
  const bool plain = visible && m_peek.shown();
  andromeda.column.layout(renderer, place, sw, scale, plain ? m_password.text() : std::string_view{});
  const bool plainChanged = std::exchange(m_plainOnScreen, plain) != plain;
  if (plainChanged) {
    kLog.debug("drawn {} the password", plain ? "with" : "without");
  }
  if (plainChanged && !plain && m_transitionPhase == TransitionPhase::ExitComplete) {
    // The unlock waited for this frame.
    notifyTransitionStateChanged();
  }
  if (m_columnTells && !andromeda.column.unlocking()) {
    andromeda.column.setUnlocking(true);
    restartUnlockIdle();
  }
  m_clockGlass.sync(
      m_connection, *this, renderer, andromeda.column, clockBackdrop(sw, sh),
      m_config != nullptr && !lockscreenSettings(m_config->config()).clockDepth
  );
  m_clockUnplaced =
      picture && (!input.spot || (input.spot->kind == ClockSpot::Kind::Behind && m_clockGlass.waiting()));
  syncClockShown();
  AuthDimSlots dimSlots = andromeda.column.dimSlots(scale);
  dimSlots.restHint = dimSlots.restHint || m_authExtras.face || m_authExtras.fingerprint;
  dimSlots.callCard = !call.rings() ? 0.0F : LockCallCard::kBlockHeight - Tokens::spaceP32;
  // The user's own texts read by themselves, as the clock does.
  dimSlots.anywhere = m_widgetLayer->visible() && m_widgetLayer->children().size() > m_clockGlass.texts();
  updateBackdropDim(place, dimSlots, sw, sh);
  m_cards.layout(renderer, place, scale);
  m_callCard.setState(std::move(call));
  m_callCard.layout(renderer, place.columnCx, place.cardBottom, scale);
  const countdown::Clock now = countdown::Clock::now();
  m_timerCard.layout(renderer, place.columnCx, place.cardBottom, scale, now);
  if (const auto wait = m_timerCard.nextChange(now); wait.has_value()) {
    m_timerSecond.start(*wait, [this] { requestLayout(); });
  } else {
    m_timerSecond.stop();
  }

  AuthChrome::State chrome;
  chrome.keyboard = m_config == nullptr || onScreenKeyboardSettings(m_config->config()).enabled;
  chrome.keyboardOpen = m_keyboard.open();
  if (const auto* menu = std::get_if<PowerMenu>(&m_power)) {
    chrome.menu = AuthChrome::Menu::Power;
    chrome.items = {
        {"moon", i18n::tr("lockscreen.power.sleep")},
        {"refresh", i18n::tr("lockscreen.power.restart")},
        {"power", i18n::tr("lockscreen.power.shutdown")},
    };
    chrome.hover = menu->hover;
  } else if (m_peopleOpen) {
    chrome.menu = AuthChrome::Menu::People;
    chrome.hover = m_peopleHover;
  }
  if (!m_others.empty()) {
    chrome.people = m_others;
    chrome.loggedIn = i18n::tr("lockscreen.people.logged-in");
    chrome.more = i18n::tr("lockscreen.people.more", "count", m_others.size() - 1);
  }
  const bool chromeShown = visible && place.chrome && m_sessionActions != nullptr;
  if (place.columnRests) {
    fillChromeRow(chrome, chromeShown);
  }
  chrome.otherPeople = i18n::tr("lockscreen.row.other-people");
  chrome.layoutName = i18n::tr("lockscreen.row.layout");
  chrome.keyboardName = i18n::tr("lockscreen.row.keyboard");
  chrome.powerName = i18n::tr("lockscreen.row.power");
  chrome.peek = andromeda.column.peekRect();
  chrome.peekName = i18n::tr("lockscreen.row.show-password");
  if (!chromeShown) {
    if (std::holds_alternative<PowerMenu>(m_power)) {
      m_power = PowerIdle{}; // inside layout: no second layout request
    }
    m_peopleOpen = false;
    chrome = {};
  }
  m_chrome.setVisible(chromeShown);
  syncChromeShown();
  LockAlert::State alert;
  const auto* asking = std::get_if<PowerAlert>(&m_power);
  if (visible && asking != nullptr) {
    static constexpr std::array<const char*, 3> kTitles{
        "lockscreen.alert.sleep-title", "lockscreen.alert.restart-title", "lockscreen.alert.shutdown-title"
    };
    static constexpr std::array<const char*, 3> kConfirms{
        "lockscreen.power.sleep", "lockscreen.power.restart", "lockscreen.power.shutdown"
    };
    const auto i = static_cast<std::size_t>(asking->action);
    alert.title = i18n::tr(kTitles[i]);
    alert.body = i18n::tr(asking->action == 0 ? "lockscreen.alert.sleep-body" : "lockscreen.alert.shutdown-body");
    alert.confirm = i18n::tr(kConfirms[i]);
  }
  m_alert.setState(std::move(alert));
  m_alert.layout(renderer, sw, sh, scale);
  m_chrome.setState(std::move(chrome));
  m_chrome.layout(renderer, sw, sh, scale, keyboardTop, m_keyboard.width(sw, sh, scale));
  m_keyboard.layout(renderer, sw, sh, scale);
  if (shake) {
    andromeda.column.playRejected();
  }
}

// Anybody can press these on a lock screen, and they would lose what the other people who are logged in have open.
bool LockSurface::refuseForOthers(std::string_view action) {
  const bool restart = action == "reboot" || action == "reboot_uefi";
  const auto in = std::ranges::find(m_others, true, &AuthPerson::loggedIn);
  if ((!restart && action != "shutdown") || in == m_others.end()) {
    return false;
  }
  m_powerError = i18n::tr(restart ? "lockscreen.people.restart" : "lockscreen.people.shutdown", "name", in->name);
  requestLayout();
  return true;
}

void LockSurface::invokeSessionAction(const SessionAction& cfg) {
  if (m_sessionActions != nullptr && !refuseForOthers(cfg.action)) {
    m_sessionActions->invoke(cfg);
  }
}

void LockSurface::requestPower(int index) {
  if (index > 0 && refuseForOthers(index == 1 ? "reboot" : "shutdown")) {
    setPower(PowerIdle{});
    return;
  }
  if (index < 0 || index > 2 || !setPower(PowerChecking{index})) {
    return;
  }
  // Sleep checks sleep inhibitors; Restart and Shut down check shutdown ones. The shell's own locks never count.
  const char* what = index == 0 ? "sleep" : "shutdown";
  // ListInhibitors is a system-bus round trip on a new connection: it runs on the SharedWorker.
  SharedWorker::instance().post<bool>(
      std::weak_ptr<void>(m_aliveGuard),
      [what] { return powerActionBlocked(listLogindInhibitors(), what, static_cast<std::uint32_t>(::getpid())); },
      [this, index](bool blocked) {
        // An unlock or a blackout while the check ran reset the flow: its answer is dropped.
        const auto* checking = std::get_if<PowerChecking>(&m_power);
        if (checking == nullptr || checking->action != index) {
          return;
        }
        if (blocked) {
          setPower(PowerAlert{index});
        } else {
          setPower(PowerIdle{});
          runPower(index, false);
        }
      }
  );
}

void LockSurface::runPower(int index, bool skipInhibitors) {
  if (m_sessionActions == nullptr) {
    return;
  }
  static constexpr std::array<const char*, 3> kActions{"suspend", "reboot", "shutdown"};
  const auto i = static_cast<std::size_t>(index);
  m_powerError.clear();
  auto failed = [this, alive = std::weak_ptr<void>(m_aliveGuard)] {
    if (alive.expired()) {
      return;
    }
    m_powerError = i18n::tr("lockscreen.power.blocked");
    requestLayout();
  };
  if (skipInhibitors) {
    m_sessionActions->requestPowerSkippingInhibitors(kActions[i], std::move(failed));
  } else if (index == 0) {
    m_sessionActions->requestSuspend(std::move(failed));
  } else if (index == 1) {
    m_sessionActions->requestReboot(std::move(failed));
  } else {
    m_sessionActions->requestShutdown(std::move(failed));
  }
}

void LockSurface::attachKeyboard() {
  m_keyboard.attach(
      *m_content, m_animations,
      {
          .key =
              [this](const KeyboardEvent& event) {
                if (m_onScreenKey) {
                  m_onScreenKey(event);
                }
              },
          .changed = [this] { requestLayout(); },
          .seatKeymap = [this] { return m_connection.keymapText(); },
          .layouts = [] { return oskLayoutsFor(i18n::Service::instance().language()); },
      }
  );
}

void LockSurface::configureKeyboard() {
  const OnScreenKeyboardConfig& config =
      m_config != nullptr ? onScreenKeyboardSettings(m_config->config()) : OnScreenKeyboardConfig{};
  m_keyboard.configure(oskDesignFromName(config.design), oskLookFromName(config.look), OskPlace::Lock);
  if (!config.enabled || !m_locked) {
    m_keyboard.setOpen(false);
  }
}

bool LockSurface::keyboardPress(OskModel::Contact contact, float x, float y) {
  if (!m_locked
      || m_blackout
      || m_alert.shown()
      || m_chrome.hitTest(x, y).target != AuthChrome::Target::None
      || !m_keyboard.press(contact, x, y)) {
    return false;
  }
  finishIntro();
  startUnlocking();
  setPower(PowerIdle{});
  scheduleKeyboardRepeat();
  return true;
}

void LockSurface::scheduleKeyboardRepeat() {
  const auto next = m_keyboard.repeatAt();
  if (!next.has_value()) {
    m_keyboardRepeat.stop();
    return;
  }
  const auto wait = std::chrono::ceil<std::chrono::milliseconds>(*next - OskOverlay::Clock::now());
  m_keyboardRepeat.start(std::max(wait, std::chrono::milliseconds(1)), [this] {
    m_keyboard.tick();
    scheduleKeyboardRepeat();
  });
}

bool LockSurface::onTouchEvent(const TouchEvent& event) {
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  switch (event.phase) {
  case TouchEvent::Phase::Down:
    return keyboardPress(event.id, x, y);
  case TouchEvent::Phase::Motion:
    m_keyboard.move(event.id, x, y);
    break;
  case TouchEvent::Phase::Up:
  case TouchEvent::Phase::Cancel:
    m_keyboard.release(event.id);
    scheduleKeyboardRepeat();
    break;
  }
  return true;
}

void LockSurface::setPeople(PeopleService* people) {
  m_people = people;
  m_others = authPeople(people);
  if (m_plain) {
    for (AuthPerson& person : m_others) {
      person.picture.clear();
    }
  }
  if (m_others.size() < 2) {
    m_peopleOpen = false;
  }
  requestLayout();
}

void LockSurface::closePeople() {
  m_peopleOpen = false;
  m_peopleHover = -1;
  requestLayout();
}

void LockSurface::switchTo(int person) {
  closePeople();
  if (m_people == nullptr || person < 0 || static_cast<std::size_t>(person) >= m_others.size()) {
    return;
  }
  m_powerError.clear();
  const AuthPerson& to = m_others[static_cast<std::size_t>(person)];
  m_people->switchTo(to.login, [this, alive = std::weak_ptr<void>(m_aliveGuard), name = to.name](const std::string&) {
    if (alive.expired()) {
      return;
    }
    m_powerError = i18n::tr("lockscreen.people.failed", "name", name);
    requestLayout();
  });
}

bool LockSurface::handleChromePress(float x, float y) { return pressChrome(m_chrome.hitTest(x, y)); }

void LockSurface::closeChromeMenus() {
  if (std::holds_alternative<PowerMenu>(m_power)) {
    setPower(PowerIdle{});
  }
  closePeople();
}

void LockSurface::syncChromeShown() {
  if (auto* andromeda = std::get_if<AndromedaScene>(&m_scene); andromeda != nullptr) {
    m_chrome.setShown(authLayout() == AuthLayout::Picture ? andromeda->column.unlockShown() : 1.0F);
  }
}

void LockSurface::rest() {
  std::get<AndromedaScene>(m_scene).column.setUnlocking(false);
  if (authLayout() == AuthLayout::Picture) {
    closeChromeMenus();
    m_keyboard.setOpen(false);
    if (m_chrome.focusedArea() != nullptr) {
      m_chrome.dropFocus();
      focusPasswordField();
    }
  }
  requestLayout();
}

void LockSurface::fillChromeRow(AuthChrome::State& chrome, bool chromeShown) const {
  chrome.row = true;
  if (!chromeShown) {
    return;
  }
  chrome.batteryLow = !m_statusIsland.batteryLow.empty();
  chrome.batteryGlyph = m_statusIsland.batteryGlyph;
  chrome.batteryText = m_statusIsland.batteryText;
  chrome.networkGlyph = m_statusIsland.networkGlyph;
  if (m_hasMultipleLayouts && m_layoutSwitchable) {
    chrome.layoutLabel = m_layoutLabel;
  }
}

bool LockSurface::pressChrome(AuthChrome::Hit hit) {
  switch (hit.target) {
  case AuthChrome::Target::Peek:
    closeChromeMenus();
    m_peek.hold(std::nullopt);
    return true;
  case AuthChrome::Target::Person:
    setPower(PowerIdle{});
    switchTo(hit.index);
    return true;
  case AuthChrome::Target::People: {
    const bool open = !m_peopleOpen;
    setPower(PowerIdle{});
    closePeople();
    m_peopleOpen = open;
    return true;
  }
  case AuthChrome::Target::Power:
    closePeople();
    setPower(std::holds_alternative<PowerMenu>(m_power) ? PowerState{PowerIdle{}} : PowerState{PowerMenu{}});
    return true;
  case AuthChrome::Target::Item: {
    if (m_sessionActions == nullptr) {
      setPower(PowerIdle{});
      return true;
    }
    requestPower(hit.index);
    return true;
  }
  case AuthChrome::Target::Menu:
    return true;
  case AuthChrome::Target::Keyboard:
    setPower(PowerIdle{});
    m_keyboard.toggle();
    focusPasswordField();
    return true;
  case AuthChrome::Target::Layout:
    closeChromeMenus();
    if (m_onCycleLayout) {
      m_onCycleLayout();
    }
    return true;
  case AuthChrome::Target::Session:
  case AuthChrome::Target::None:
    break;
  }
  if (std::holds_alternative<PowerMenu>(m_power)) {
    setPower(PowerIdle{});
    return true;
  }
  if (m_peopleOpen) {
    closePeople();
    return true;
  }
  return false;
}

bool LockSurface::setPower(PowerState next) {
  const std::size_t from = m_power.index();
  const std::size_t to = next.index();
  constexpr std::size_t kIdle = 0;
  constexpr std::size_t kMenu = 1;
  constexpr std::size_t kChecking = 2;
  constexpr std::size_t kAlert = 3;
  const bool allowed = to == kIdle || (from == kIdle && to == kMenu) || (from == kMenu && (to == kMenu || to == kChecking))
      || (from == kChecking && to == kAlert);
  if (!allowed) {
    return false;
  }
  m_power = next;
  requestLayout();
  return true;
}

// Rulebook 9.15: Glance and Picture unlock on any key, click or pointer move, the other layouts on the first typed
// character or a click on the field; out after 10 s idle with an empty field.
AuthLayout LockSurface::authLayout() const {
  return authLayoutFromName(m_config != nullptr ? lockscreenSettings(m_config->config()).layout : std::string{});
}

bool LockSurface::columnRests() const {
  const AuthLayout layout = authLayout();
  return layout == AuthLayout::Glance || layout == AuthLayout::Picture;
}

void LockSurface::noteInput() {
  const auto* andromeda = std::get_if<AndromedaScene>(&m_scene);
  if (andromeda == nullptr) {
    return;
  }
  if (columnRests()) {
    startUnlocking();
  } else if (andromeda->column.unlocking()) {
    restartUnlockIdle();
  }
}

void LockSurface::startUnlocking() {
  auto* andromeda = std::get_if<AndromedaScene>(&m_scene);
  if (andromeda == nullptr || !m_locked) {
    return;
  }
  if (!andromeda->column.unlocking()) {
    andromeda->column.setUnlocking(true);
    requestLayout();
  }
  restartUnlockIdle();
}

void LockSurface::restartUnlockIdle() {
  m_unlockIdle.start(std::chrono::seconds(10), [this] {
    if (m_password.empty() && !m_authenticating && !m_columnTells) {
      rest();
    }
  });
}

void LockSurface::endUnlocking() {
  auto* andromeda = std::get_if<AndromedaScene>(&m_scene);
  if (andromeda == nullptr
      || authLayout() == AuthLayout::Glance
      || m_columnTells
      || !andromeda->column.unlocking()) {
    return;
  }
  m_unlockIdle.stop();
  rest();
}

void fillLockWidgetData(
    LockCards::Data& data, const LockscreenConfig& lock, const WeatherService* weather, const AuthColumn::Status& status
) {
  data.widgetIds = LockCards::widgetList(lock.widgets);
  data.bottomSlot = lock.bottomSlot;
  data.battery = status.batteryText;
  if (weather != nullptr && weather->enabled() && weather->hasData()) {
    const auto& current = weather->snapshot().current;
    data.weather = std::format("{}°", static_cast<int>(std::lround(weather->displayTemperature(current.temperatureC))));
    data.weatherLabel = WeatherService::shortDescriptionForCode(current.weatherCode);
  }
}

// One layout at each minute (or second, with clock_seconds) boundary keeps the clock right without idle frames.
namespace {
  bool g_clockPowerSaver = false;
} // namespace

void setLockClockPowerSaver(bool powerSaver) { g_clockPowerSaver = powerSaver; }

SharedTextureScreen lockBlurredScreen(
    int width, int height, WallpaperFillMode fillMode, Color fillColor, const WallpaperSpanParams& span,
    float intensity
) {
  return {
      .width = width,
      .height = height,
      .fillMode = fillMode,
      .fillColor = fillColor,
      .span = span,
      .sigma = intensity * kBackdropSigma,
      .saturation = Tokens::blurSaturation,
  };
}

AuthClockOptions lockClockOptions(const LockscreenConfig& lock, bool h24) {
  return {
      .style = lock.clockStyle,
      .h24 = h24,
      .seconds = lock.clockSeconds,
      .stacked = lock.clockStacked,
      .axes = {.weight = lock.clockWeight, .width = lock.clockWidth, .round = lock.clockRound, .slant = lock.clockSlant},
      .color = lock.clockColor,
      .material = lock.clockMaterial,
      .frost = lock.clockFrost,
      .motion = lock.clockMotion && !g_clockPowerSaver && MotionService::instance().enabled()
          && !MotionService::instance().reduced(),
  };
}

AuthGreetingOptions lockGreetingOptions(const LockscreenConfig& lock, std::uint32_t play, bool waiting) {
  return {
      .enabled = lock.greeting,
      .text = lock.greetingText,
      .font = lock.greetingFont,
      .animation = lock.greetingAnimation,
      .after = lock.greetingAfter,
      // A one-off of a few seconds: power saver, which stills the clock's endless motion, leaves it playing.
      .motion = MotionService::instance().enabled() && !MotionService::instance().reduced(),
      .play = play,
      .waiting = waiting,
  };
}

AuthLogoOptions lockLogoOptions(const LockscreenConfig& lock, std::uint32_t play, bool waiting) {
  return {
      .enabled = lock.logo,
      .motion = MotionService::instance().enabled() && !MotionService::instance().reduced(),
      .play = play,
      .waiting = waiting,
  };
}

bool lockEyeShown(const LockscreenConfig& lock) noexcept { return lock.eye && !lock.logo; }

void fillLockEye(AuthColumn::State& state, const LockscreenConfig& lock, std::uint32_t arrivals) {
  state.eye = lockEyeShown(lock);
  // Power saver, which stills the clock's endless motion, leaves only its answers to what the user does.
  state.eyeIdle = !g_clockPowerSaver;
  state.eyeArrivals = arrivals;
}

void LockSurface::playIntro(LockIntro intro) {
  m_introHeld = {};
  // Under the enter transition it would play behind the cover; it starts once the lock screen shows, and stays hidden
  // until then.
  if (enterTransitionShowing()) {
    m_introAfterEnter = intro;
    requestLayout();
    return;
  }
  m_introAfterEnter = {};
  startIntro(intro);
}

void LockSurface::startIntro(LockIntro intro) {
  m_greetingPlay += intro.greeting ? 1U : 0U;
  m_logoPlay += intro.logo ? 1U : 0U;
  m_eyeArrivals += intro.eye ? 1U : 0U;
  requestLayout();
}

void LockSurface::holdIntro(LockIntro intro) {
  m_introHeld = intro;
  requestLayout();
}

bool LockSurface::enterTransitionShowing() const noexcept {
  switch (m_transitionPhase) {
  case TransitionPhase::Cover:
  case TransitionPhase::FinalPrime:
  case TransitionPhase::Entering:
    return true;
  case TransitionPhase::Ready:
    return m_enterTransitionRequested;
  default:
    return false;
  }
}

void LockSurface::finishIntro() {
  if (auto* andromeda = std::get_if<AndromedaScene>(&m_scene)) {
    andromeda->column.finishIntro();
  }
}

void LockSurface::startAndromedaClock() {
  const bool seconds = m_config != nullptr && [&] {
    const LockscreenConfig& lock = lockscreenSettings(m_config->config());
    const AuthClockOptions options = lockClockOptions(lock, formatIs24Hour(localeSettings(m_config->config()).timeFormat));
    return clockTicksSeconds(clockStyleById(lock.clockStyle), lock.clockSeconds, options.motion, options.axes);
  }();
  const std::int64_t period = seconds ? 1000 : 60000;
  const auto now = std::chrono::system_clock::now();
  const auto into = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % period;
  m_andromedaClock.start(std::chrono::milliseconds(period - into + 5), [this] {
    requestLayout();
    startAndromedaClock();
  });
}

void LockSurface::setClockGradient(std::uint32_t from, std::uint32_t to) {
  if (m_clockGradientFrom == from && m_clockGradientTo == to) {
    return;
  }
  m_clockGradientFrom = from;
  m_clockGradientTo = to;
  requestLayout();
}

void LockSurface::setStatus(const AuthColumn::Status& status) {
  if (m_statusIsland == status) {
    return;
  }
  m_statusIsland = status;
  requestUpdate();
}

void LockSurface::setAuthExtras(const AuthExtras& extras) {
  if (m_authExtras == extras) {
    return;
  }
  m_authExtras = extras;
  requestUpdate();
}

// What a screen reader hears: the field by the name of what it takes now, and the line under it as its description.
void LockSurface::updateAccessibleField() {
  std::string name =
      m_authExtras.prompt.empty() ? i18n::tr("lockscreen.password-placeholder") : m_authExtras.prompt;
  std::string description =
      m_authenticating ? m_status : lock_prompt::columnHint(promptInput(), translateKey).text;
  const Accessible* now = m_passwordField->accessible();
  if (now != nullptr && now->drawnElsewhere && now->name == name && now->description == description) {
    return;
  }
  Accessible& field = m_passwordField->accessibleState();
  field.name = std::move(name);
  field.description = std::move(description);
  // Andromeda and Ryoku draw the password themselves over the transparent field.
  field.drawnElsewhere = true;
}

void LockSurface::updateCopy() {
  updateAccessibleField();
  m_passwordField->setValue(m_password.text());
  m_passwordField->setEnabled(!m_authenticating);
  if (m_passwordRevealButton != nullptr) {
    m_passwordRevealButton->setEnabled(!m_authenticating);
  }
  if (m_loginButton != nullptr) {
    m_loginButton->setEnabled(!m_authenticating);
  }
  for (Button* button : m_sessionButtons) {
    if (button != nullptr) {
      button->setEnabled(!m_authenticating);
    }
  }

  const lockscreen_login_box::LoginBoxStyle style = resolveLoginStyle();

  if (m_authPanel != nullptr && m_authLabel != nullptr) {
    bool isError = false;
    const std::string text = resolveStatusText(style, isError);
    const bool show = m_locked && !m_blackout && !text.empty() && isLoginBoxEnabled();
    m_authPanel->setVisible(show);
    m_authLabel->setVisible(show);
    if (show) {
      m_authLabel->setText(text);
      m_authLabel->setColor(colorSpecFromRole(isError ? ColorRole::DangerText : ColorRole::Label2));
    }
  }

  if (m_layoutChip != nullptr) {
    const bool show =
        m_locked && !m_blackout && style.showKeyboardLayout && m_hasMultipleLayouts && isLoginBoxEnabled();
    m_layoutChip->setVisible(show);
    if (show) {
      m_layoutChip->setGlyph("keyboard");
      m_layoutChip->setText(m_layoutLabel.empty() ? "—" : m_layoutLabel);
      m_layoutChip->setEnabled(m_layoutSwitchable);
    }
  }
}

std::vector<SessionAction> LockSurface::resolveSessionActions() const {
  const std::vector<SessionAction> src =
      m_config != nullptr ? sessionSettings(m_config->config()).actions : defaultSessionActions();
  return lockscreen::resolveSessionActions(src, defaultSessionActions());
}

void LockSurface::ensureLayoutChipInPasswordRow() {
  if (m_layoutChip == nullptr || m_loginContentRow == nullptr || m_passwordField == nullptr) {
    return;
  }
  if (m_layoutChip->parent() == m_loginContentRow) {
    // Keep the keyboard chip before the password field.
    const auto& children = m_loginContentRow->children();
    if (!children.empty() && children.front().get() == m_layoutChip) {
      return;
    }
  }

  Node* currentParent = m_layoutChip->parent();
  if (currentParent == nullptr) {
    return;
  }

  std::unique_ptr<Node> owned = currentParent->removeChild(m_layoutChip);
  if (owned == nullptr) {
    return;
  }

  std::unique_ptr<Node> password;
  std::unique_ptr<Node> loginButton;
  if (m_passwordField->parent() == m_loginContentRow) {
    password = m_loginContentRow->removeChild(m_passwordField);
  }
  if (m_loginButton != nullptr && m_loginButton->parent() == m_loginContentRow) {
    loginButton = m_loginContentRow->removeChild(m_loginButton);
  }

  m_loginContentRow->addChild(std::move(owned));
  if (password != nullptr) {
    m_loginContentRow->addChild(std::move(password));
  }
  if (loginButton != nullptr) {
    m_loginContentRow->addChild(std::move(loginButton));
  }
}

void LockSurface::rebuildSessionButtons() {
  if (m_sessionRow == nullptr) {
    return;
  }

  const auto actions = resolveSessionActions();
  constexpr bool showShortcuts = true;
  std::vector<std::string> badges;
  badges.reserve(actions.size());
  std::vector<std::string> keys;
  keys.reserve(actions.size());
  for (const auto& action : actions) {
    badges.push_back(
        showShortcuts && action.lockscreenShortcut.has_value() ? keyChordDisplayLabel(*action.lockscreenShortcut)
                                                               : std::string{}
    );
    keys.push_back(
        action.action + "|" + (action.label.value_or("")) + "|" + (action.glyph.value_or("")) + "|" + badges.back()
    );
  }
  if (keys == m_lastSessionActionKeys && !m_sessionButtons.empty()) {
    return;
  }
  m_lastSessionActionKeys = std::move(keys);

  while (!m_sessionRow->children().empty()) {
    m_sessionRow->removeChild(m_sessionRow->children().front().get());
  }
  m_sessionButtons.clear();

  if (m_sessionActions == nullptr) {
    return;
  }

  for (std::size_t i = 0; i < actions.size(); ++i) {
    const auto& cfg = actions[i];
    const std::string_view labelKey =
        cfg.action == "lock_and_suspend" ? session_action::labelKey("suspend") : session_action::labelKey(cfg.action);
    const std::string labelText = cfg.label.has_value() && !cfg.label->empty() ? *cfg.label : i18n::tr(labelKey);
    auto button = ui::button({
        .out = nullptr,
        .text = labelText,
        .glyph = cfg.glyph.has_value() && !cfg.glyph->empty() ? *cfg.glyph : session_action::defaultGlyph(cfg.action),
        .fontSize = Style::fontSizeCaption,
        .glyphSize = 16.0F,
        .contentAlign = ButtonContentAlign::Center,
        .variant = lockscreenSessionVariant(cfg.variant),
        .minHeight = 0.0F,
        .maxHeight = 0.0F,
        .paddingV = Style::spaceXs,
        .paddingH = Style::spaceSm,
        .gap = Style::spaceXs,
        .radius = Style::scaledRadiusMd(),
        .flexGrow = 1.0F,
        .onClick =
            [this, cfg] { invokeSessionAction(cfg); },
        .configure =
            [hint = badges[i]](Button& control) {
              control.setDirection(FlexDirection::Horizontal);
              control.setAlign(FlexAlign::Center);
              control.setJustify(FlexJustify::Center);
              control.setFillHeight(true);
              // An inline trailing hint, not the corner badge: these buttons are too
              // compact for an overlay, which would cover the centered label.
              if (!hint.empty()) {
                auto hintLabel = std::make_unique<Label>();
                hintLabel->setText(hint);
                hintLabel->setFontSize(Style::fontSizeCaption * 0.85F);
                hintLabel->setOpacity(0.6F);
                control.addChild(std::move(hintLabel));
              }
            },
    });
    m_sessionButtons.push_back(button.get());
    m_sessionRow->addChild(std::move(button));
  }
}

void LockSurface::syncRegularExtras(Renderer& renderer) {
  const lockscreen_login_box::LoginBoxStyle style = resolveLoginStyle();
  const bool regular =
      m_locked && !m_blackout && isLoginBoxEnabled() && style.layout == lockscreen_login_box::LayoutMode::Regular;
  const bool mediaReady = m_mpris != nullptr && m_mpris->activePlayer().has_value();
  const bool weatherReady = m_weather != nullptr && m_weather->enabled() && m_weather->hasData();
  const auto extras = lockscreen_login_box::resolveInfoExtrasVisibility(regular, style, mediaReady, weatherReady);

  if (m_mediaBlock != nullptr && extras.showMedia && m_mediaTitle != nullptr && m_mediaArtist != nullptr) {
    const auto active = m_mpris != nullptr ? m_mpris->activePlayer() : std::nullopt;
    std::string title;
    std::string artist;
    std::string artUrl;
    if (active.has_value()) {
      title = active->title;
      artist = joinedArtists(active->artists);
      artUrl = mpris::effectiveArtUrl(*active);
    }
    if (title.empty()) {
      title = i18n::tr("desktop-widgets.media.nothing-playing");
    }
    const bool titleChanged = title != m_lastMediaTitle;
    const bool artistChanged = artist != m_lastMediaArtist;
    const bool artChanged = artUrl != m_lastArtUrl;
    if (titleChanged) {
      m_lastMediaTitle = title;
      m_mediaTitle->setText(title);
    }
    if (artistChanged) {
      m_lastMediaArtist = artist;
      m_mediaArtist->setText(artist);
      m_mediaArtist->setVisible(!artist.empty());
    }
    if (artChanged || (m_mediaArt != nullptr && !artUrl.empty() && !m_mediaArt->hasImage())) {
      m_lastArtUrl = artUrl;
      const int targetPx = static_cast<int>(std::round(kMediaArtSize * std::max(1.0F, m_regularContentScale)));
      bool hasArt = false;
      if (m_mediaArt != nullptr) {
        if (!artUrl.empty()) {
          const std::string artPath = mpris::resolveArtworkSource(
              m_httpClient, m_pendingArtDownloads, artUrl, [this] { requestUpdate(); }, m_aliveGuard
          );
          if (!artPath.empty()) {
            hasArt = m_mediaArt->load(
                         renderer, artPath, {.targetSize = targetPx, .mipmap = true, .decode = {.centerSquareCrop = true}}
                     ) != ImageLoad::Failed;
          }
          if (!hasArt) {
            m_mediaArt->clear(renderer);
          }
        } else {
          m_mediaArt->clear(renderer);
        }
        m_mediaArt->setVisible(hasArt);
      }
      if (m_mediaFallbackGlyph != nullptr) {
        m_mediaFallbackGlyph->setVisible(!hasArt);
      }
    }
  }

  if (m_weatherBlock != nullptr) {
    // Visibility/budgets are owned by layout; only push content when shown.
    if (extras.showWeather && m_weatherGlyph != nullptr && m_weatherTemp != nullptr && m_weatherMeta != nullptr) {
      std::string fingerprint;
      std::string glyphName = "weather-cloud";
      std::string tempText = "--";
      std::string metaText;
      std::vector<std::tuple<std::string, std::string, std::string>> forecast;

      if (weatherReady) {
        const auto& snapshot = m_weather->snapshot();
        glyphName = WeatherService::glyphForCode(snapshot.current.weatherCode, snapshot.current.isDay);
        const int temp = static_cast<int>(std::lround(m_weather->displayTemperature(snapshot.current.temperatureC)));
        tempText = std::format("{}{}", temp, m_weather->displayTemperatureUnit());
        const bool imperial = m_weather->useImperial();
        const double wind = imperial ? snapshot.current.windSpeedKmh * 0.621371 : snapshot.current.windSpeedKmh;
        const char* windUnit = imperial
            ? "mph"
            : (snapshot.currentUnits.windSpeed.empty() ? "km/h" : snapshot.currentUnits.windSpeed.c_str());
        metaText = std::format("{} {}", static_cast<int>(std::lround(wind)), windUnit);
        constexpr bool showLocation = true;
        if (showLocation && !snapshot.locationName.empty()) {
          metaText = std::format("{} · {}", metaText, snapshot.locationName);
        }

        const bool weatherAlone = extras.showWeather && !extras.showMedia;
        const int forecastDayCount = weatherAlone ? kForecastDayCountAlone : kForecastDayCountPaired;
        const bool firstForecastIsToday = !snapshot.forecastDays.empty()
            && snapshot.forecastDays.front().dateIso == todayIso(snapshot.utcOffsetSeconds);
        const std::size_t forecastStart = firstForecastIsToday ? 1 : 0;
        for (int i = 0; i < forecastDayCount; ++i) {
          const std::size_t dayIndex = forecastStart + static_cast<std::size_t>(i);
          if (dayIndex >= snapshot.forecastDays.size()) {
            break;
          }
          const auto& day = snapshot.forecastDays[dayIndex];
          forecast.emplace_back(
              weekdayAbbrev(day.dateIso), WeatherService::glyphForCode(day.weatherCode, true),
              std::format(
                  "{}°/{}°", static_cast<int>(std::lround(m_weather->displayTemperature(day.temperatureMinC))),
                  static_cast<int>(std::lround(m_weather->displayTemperature(day.temperatureMaxC)))
              )
          );
        }
        fingerprint = std::format(
            "{}|{}|{}|{}|{}|{}", glyphName, tempText, metaText, forecast.size(), showLocation, weatherAlone
        );
      } else {
        fingerprint = "nodata";
      }

      if (fingerprint != m_lastWeatherFingerprint) {
        m_lastWeatherFingerprint = fingerprint;
        m_weatherGlyph->setGlyph(glyphName);
        m_weatherTemp->setText(tempText);
        m_weatherMeta->setText(metaText);
        m_weatherMeta->setVisible(!metaText.empty());
        for (std::size_t i = 0; i < m_forecastColumns.size(); ++i) {
          auto& column = m_forecastColumns[i];
          const bool visible = i < forecast.size();
          if (column.column != nullptr) {
            column.column->setVisible(visible);
          }
          if (!visible) {
            continue;
          }
          column.day->setText(std::get<0>(forecast[i]));
          column.glyph->setGlyph(std::get<1>(forecast[i]));
          column.temps->setText(std::get<2>(forecast[i]));
          column.temps->setVisible(true);
        }
      }
    } else {
      m_lastWeatherFingerprint.clear();
    }
  }
}

lockscreen_login_box::LoginBoxStyle LockSurface::resolveLoginStyle() const {
  if (m_config == nullptr) {
    return lockscreen_login_box::LoginBoxStyle{};
  }
  if (const DesktopWidgetState* loginBox = lockscreen_login_box::findForOutput(
          m_config->config().features.get<LockscreenWidgetsConfig>().widgets, m_connection.outputs(), m_outputKey
      );
      loginBox != nullptr) {
    return lockscreen_login_box::resolveStyle(loginBox->settings);
  }
  return lockscreen_login_box::LoginBoxStyle{};
}

bool LockSurface::isLoginBoxEnabled() const {
  if (m_config == nullptr) {
    return true;
  }
  if (const DesktopWidgetState* loginBox = lockscreen_login_box::findForOutput(
          m_config->config().features.get<LockscreenWidgetsConfig>().widgets, m_connection.outputs(), m_outputKey
      );
      loginBox != nullptr) {
    return loginBox->enabled;
  }
  return true;
}

namespace {
  lock_prompt::PasswordReason promptPasswordReason(PasswordRequirement::Reason reason) {
    switch (reason) {
    case PasswordRequirement::Reason::Attempts:
      return lock_prompt::PasswordReason::Attempts;
    case PasswordRequirement::Reason::Age:
      return lock_prompt::PasswordReason::Age;
    case PasswordRequirement::Reason::LockDown:
      return lock_prompt::PasswordReason::LockDown;
    case PasswordRequirement::Reason::None:
    case PasswordRequirement::Reason::Phone:
      break;
    }
    return lock_prompt::PasswordReason::None;
  }
} // namespace

lock_prompt::Input LockSurface::promptInput() const {
  return {
      .status = m_status,
      .statusError = m_error,
      .readyText = i18n::tr("lockscreen.ready"),
      .prompting = !m_authExtras.prompt.empty(),
      .typing = !m_password.empty(),
      .authenticating = m_authenticating,
      .capsLock = m_capsLock,
      .face = m_authExtras.face,
      .faceOnRequest = m_authExtras.faceOnRequest,
      .fingerprint = m_authExtras.fingerprint,
      .faceExhausted = m_authExtras.faceExhausted,
      .faceUnavailable = m_authExtras.faceUnavailable,
      .fingerprintLockedOut = m_authExtras.fingerprintLockedOut,
      .fingerprintBusy = m_authExtras.fingerprintBusy,
      .fingerprintPaused = m_authExtras.fingerprintPaused,
      .accountNotice = m_authExtras.accountNotice,
      .passwordReason = promptPasswordReason(m_authExtras.passwordReason),
      .keyNotice = m_keyNotice,
  };
}

std::string LockSurface::resolveStatusText(const lockscreen_login_box::LoginBoxStyle& style, bool& isError) const {
  isError = false;
  // The Andromeda column shows the prompt in the field; here the line carries it.
  if (!m_authExtras.prompt.empty() && !m_authenticating) {
    isError = m_error;
    const std::string prompt =
        m_status.empty() ? m_authExtras.prompt : std::format("{} {}", m_status, m_authExtras.prompt);
    return m_error ? prompt : lock_prompt::withKeyNotice(prompt, m_keyNotice);
  }
  if (!m_powerError.empty()) {
    isError = true;
    return m_powerError;
  }
  // Errors always show. Caps Lock has its own toggle. Everything else (idle hint,
  // authenticating, PAM prompts) is gated by showUnlockHint.
  if (m_error) {
    isError = true;
    return m_status;
  }
  if (m_capsLock && style.showCapsLock) {
    isError = true;
    return lock_prompt::withKeyNotice(i18n::tr("lockscreen.caps-lock-on"), m_keyNotice);
  }
  // The system's notice on the last refused password stays, typing or not.
  if (!m_authenticating && !m_error && !m_authExtras.accountNotice.empty()) {
    isError = true;
    return lock_prompt::withKeyNotice(m_authExtras.accountNotice, m_keyNotice);
  }
  // A way in that is off until the next lock reads as an error: it shows with the hint hidden too.
  if (!m_authenticating && !m_error && m_password.empty()) {
    if (const lock_prompt::Hint off = lock_prompt::offHint(promptInput(), translateKey); !off.text.empty()) {
      isError = true;
      return lock_prompt::withKeyNotice(off.text, m_keyNotice);
    }
  }
  // A key gesture is told with the hint hidden too.
  if (!m_authenticating && !m_keyNotice.empty()) {
    const bool ready = m_status.empty() || m_status == i18n::tr("lockscreen.ready");
    return lock_prompt::withKeyNotice(ready || !style.showUnlockHint ? std::string{} : m_status, m_keyNotice);
  }
  if (!style.showUnlockHint) {
    return {};
  }
  if (m_authenticating || !m_status.empty()) {
    return m_status;
  }
  return i18n::tr("lockscreen.ready");
}

void LockSurface::applyWallpaperTexture() {
  if (!m_wallpaperDirty) {
    return;
  }

  bool loaded = true;
  Color color = rgba(0.0F, 0.0F, 0.0F, 1.0F);
  if (parseColorWallpaperPath(m_wallpaperPath, color)) {
    m_wallpaperLease.reset();
    m_pendingWallpaperLease.reset();
    m_shownWallpaperPath.clear();
    m_pendingWallpaperPath.clear();
    m_wallpaper->setSources(
        WallpaperSourceKind::Color, {}, color, WallpaperSourceKind::Image, {}, rgba(0.0F, 0.0F, 0.0F, 1.0F), 0.0F, 0.0F,
        0.0F, 0.0F
    );
    m_wallpaper->setTransition(WallpaperTransition::Fade, 0.0F, TransitionParams{});
    m_wallpaper->setFillMode(m_wallpaperFillMode);
    m_wallpaper->setFillColor(m_wallpaperFillColor);
  } else if (m_textureCache != nullptr && !m_wallpaperPath.empty()) {
    m_wallpaperLease.setCoverage(m_wallpaperCoverage);
    m_pendingWallpaperLease.setCoverage(m_wallpaperCoverage);
    if (m_shownWallpaperPath == m_wallpaperPath) {
      m_pendingWallpaperLease.reset();
      m_pendingWallpaperPath.clear();
    } else if (m_pendingWallpaperPath != m_wallpaperPath && renderContext() != nullptr) {
      m_pendingWallpaperLease = m_textureCache->acquire(
          SharedTextureRequest{.path = m_wallpaperPath, .coverage = m_wallpaperCoverage},
          &renderContext()->backend(),
          [this] {
            m_wallpaperDirty = true;
            requestLayout();
          }
      );
      m_pendingWallpaperPath = m_pendingWallpaperLease.empty() ? std::string{} : m_wallpaperPath;
    }

    if (!m_pendingWallpaperLease.empty()) {
      if (m_pendingWallpaperLease.failed()) {
        kLog.warn("failed to load lockscreen wallpaper {}", m_pendingWallpaperPath);
        m_pendingWallpaperLease.reset();
      } else if (m_pendingWallpaperLease.texture().id != 0
                 // A picture that rests sharp changes together with its blurred copy.
                 && (m_pendingBlurredLease.empty()
                     || m_pendingBlurredLease.failed()
                     || m_pendingBlurredLease.texture().id != 0)) {
        m_wallpaperLease = std::move(m_pendingWallpaperLease);
        m_shownWallpaperPath = std::move(m_pendingWallpaperPath);
        m_pendingWallpaperPath.clear();
      }
    }

    const TextureHandle wallpaperTexture = m_wallpaperLease.texture();
    if (wallpaperTexture.id == 0) {
      loaded = false;
    } else {
      loaded = m_pendingWallpaperLease.empty();
      m_wallpaper->setTextures(
          wallpaperTexture.id, {}, static_cast<float>(wallpaperTexture.width),
          static_cast<float>(wallpaperTexture.height), 0.0F, 0.0F
      );
      m_wallpaper->setTransition(WallpaperTransition::Fade, 0.0F, TransitionParams{});
      m_wallpaper->setFillMode(m_wallpaperFillMode);
      m_wallpaper->setFillColor(m_wallpaperFillColor);
    }
  } else if (m_wallpaperPath.empty()) {
    m_wallpaperLease.reset();
    m_pendingWallpaperLease.reset();
    m_shownWallpaperPath.clear();
    m_pendingWallpaperPath.clear();
    m_wallpaper->setTextures({}, {}, 0.0F, 0.0F, 0.0F, 0.0F);
  } else {
    loaded = false;
  }

  m_wallpaperDirty = !loaded;
}

void LockSurface::syncBlurredCopy() {
  if (!m_restsSharp || m_textureCache == nullptr || renderContext() == nullptr || width() == 0 || height() == 0) {
    m_blurredLease.reset();
    m_pendingBlurredLease.reset();
    m_blurredRequest = {};
    m_blurredPath.clear();
    return;
  }
  SharedTextureRequest request{
      .path = m_wallpaperPath,
      .coverage = m_wallpaperCoverage,
      .screen = lockBlurredScreen(
          static_cast<int>(width()), static_cast<int>(height()), m_wallpaperFillMode, m_wallpaperFillColor,
          m_wallpaperSpan, m_blurIntensity
      ),
  };
  if (request != m_blurredRequest) {
    m_blurredRequest = request;
    m_pendingBlurredLease = m_textureCache->acquire(std::move(request), &renderContext()->backend(), [this] {
      m_wallpaperDirty = true;
      requestLayout();
    });
  }
}

void LockSurface::applyBackdrop() {
  if (m_blackout || width() == 0 || height() == 0) {
    return;
  }
  auto* andromeda = std::get_if<AndromedaScene>(&m_scene);
  // A still picture has a blurred copy. The compositor blurs what has none: a live wallpaper, or a background another
  // program draws. Ryoku paints an opaque scene over the background, so a blur behind it is never seen.
  const bool compositorBlurs = andromeda != nullptr
      && (m_liveWallpaper || m_wallpaperPath.empty())
      && authLayout() != AuthLayout::Picture
      && m_blurIntensity > 0.0F
      && m_connection.hasBackgroundEffectBlur();

  // How much of the blurred copy shows.
  float blurred = 0.0F;
  bool whole = false;
  if (m_restsSharp && andromeda != nullptr) {
    if (m_pendingBlurredLease.texture().id != 0 && m_blurredRequest.path == m_shownWallpaperPath) {
      m_blurredLease = std::move(m_pendingBlurredLease);
      m_blurredPath = m_blurredRequest.path;
    }
    // The sharp picture stays until a copy of the same image is ready.
    const bool ready = m_blurredLease.texture().id != 0 && m_blurredPath == m_shownWallpaperPath;
    blurred = ready ? andromeda->column.unlockShown() : 0.0F;
    // Nothing that stands in front can be seen over the blur.
    whole = ready && andromeda->column.unlocking();
  }
  if (andromeda != nullptr) {
    m_clockGlass.setWhole(m_connection, *this, andromeda->column, whole);
  }

  syncBlurRegion(compositorBlurs, width(), height());
  // The sharp picture cross-fades into the blurred copy: one draw.
  if (const TextureHandle sharp = m_wallpaperLease.texture(); m_restsSharp && sharp.id != 0) {
    m_wallpaper->setSources(
        WallpaperSourceKind::Image, sharp.id, rgba(0.0F, 0.0F, 0.0F, 1.0F), WallpaperSourceKind::Frame,
        m_blurredLease.texture().id, rgba(0.0F, 0.0F, 0.0F, 1.0F), static_cast<float>(sharp.width),
        static_cast<float>(sharp.height), 0.0F, 0.0F
    );
    m_wallpaper->setTransition(WallpaperTransition::Fade, blurred, TransitionParams{});
  }
  // The copy is of the still: it comes through the picture that moves, which stops under it.
  m_liveWallpaperLayer->setOpacity(1.0F - blurred);
  m_live->setCovered(blurred >= 1.0F || m_saver->coversWallpaper());
  m_wallpaper->setVisible(!compositorBlurs);
  m_backdrop->setVisible(!compositorBlurs && m_wallpaperFillColor.a > 0.0F);
  applyBackdropDim();
}

LumaGrid LockSurface::wallpaperLuma(float sw, float sh) const {
  Color colour;
  if (parseColorWallpaperPath(m_wallpaperPath, colour)) {
    return colorLumaGrid(colour);
  }
  const TextureHandle texture = m_wallpaperLease.texture();
  return lumaGridOnScreen(
      m_wallpaperLease.luma(), texture.width, texture.height,
      {.width = static_cast<int>(sw),
       .height = static_cast<int>(sh),
       .fillMode = m_wallpaperFillMode,
       .fillColor = m_wallpaperFillColor,
       .span = m_wallpaperSpan}
  );
}

void LockSurface::updateBackdropDim(const AuthPlacement& place, AuthDimSlots slots, float sw, float sh) {
  const float dim = std::min(m_tintIntensity, 0.6F);
  const LumaGrid sharp = wallpaperLuma(sw, sh);
  // The Picture layout shows its picture at rest: half the dim, and more only where a text needs it.
  setBackdropDim(m_restDim, authBackdropDim(place.columnRests ? dim * 0.5F : dim, place, slots, sharp, sw, sh));
  // Unlocked, the copy shows once it is ready (applyBackdrop).
  const bool copy = m_restsSharp && m_blurredPath == m_shownWallpaperPath && !m_blurredLease.luma().empty();
  slots.unlocked = true;
  setBackdropDim(m_unlockDim, authBackdropDim(dim, place, slots, copy ? m_blurredLease.luma() : sharp, sw, sh));
  m_dimShown = m_dimShown || (m_locked && !sharp.empty());
  applyBackdropDim();
}

void LockSurface::setBackdropDim(BackdropDim& dim, float wanted) {
  if (wanted == dim.wanted) {
    return;
  }
  dim.wanted = wanted;
  if (!m_dimShown) {
    dim.drawn = wanted;
    return;
  }
  dim.glide = m_animations.drive(
      dim.glide, dim.drawn, wanted, Style::spring(Tokens::springFade),
      [this, &dim](float value) {
        dim.drawn = value;
        applyBackdropDim();
      },
      {}, this
  );
  requestRedraw();
}

void LockSurface::applyBackdropDim() {
  const auto* andromeda = std::get_if<AndromedaScene>(&m_scene);
  if (m_tintOverlay == nullptr || andromeda == nullptr) {
    return;
  }
  const float dim =
      std::lerp(m_restDim.drawn, m_unlockDim.drawn, andromeda->column.unlockShown()) * (1.0F - m_saver->shown());
  m_tintOverlay->setVisible(dim > 0.0F);
  m_tintOverlay->setStyle(RoundedRectStyle{.fill = rgba(0.0F, 0.0F, 0.0F, dim), .fillMode = FillMode::Solid});
}

void LockSurface::releaseCaptureTextures() {
  if (renderContext() == nullptr) {
    m_transitionCaptureTexture = {};
    return;
  }
  if (m_transitionCaptureTexture.id != 0) {
    renderContext()->backend().makeCurrentNoSurface();
    renderContext()->textureManager().unload(m_transitionCaptureTexture);
    m_transitionCaptureTexture = {};
  }
}

void LockSurface::syncBlurRegion(bool enabled, std::uint32_t width, std::uint32_t height) {
  const std::uint64_t key = enabled ? (static_cast<std::uint64_t>(width) << 32) | height : 0;
  if (key == m_blurRegionKey) {
    return;
  }
  m_blurRegionKey = key;
  if (enabled) {
    setBlurRegion({InputRect{.x = 0, .y = 0, .width = static_cast<int>(width), .height = static_cast<int>(height)}});
  } else {
    clearBlurRegion();
  }
}

void LockSurface::onGpuResourcesInvalidated() {
  invalidateSleepFrame();
  m_live->onGpuReset();
  m_saver->onGpuReset();
  const bool exitWasActive = m_transitionPhase == TransitionPhase::Exiting;
  const bool entryWasActive = m_transitionPhase == TransitionPhase::Cover
      || m_transitionPhase == TransitionPhase::FinalPrime
      || m_transitionPhase == TransitionPhase::Ready
      || m_transitionPhase == TransitionPhase::Entering
      || m_transitionPhase == TransitionPhase::EnterEndpoint;
  cancelTransitionAnimation();
  releaseCaptureTextures();

  if (exitWasActive) {
    m_transitionPhase = TransitionPhase::ExitComplete;
    m_transitionProgress = 0.0F;
    notifyTransitionStateChanged();
  } else if (entryWasActive) {
    m_transitionPhase = TransitionPhase::Stable;
    m_transitionProgress = 1.0F;
    notifyTransitionStateChanged();
  }

  m_wallpaperDirty = true;
  requestLayout();
}

void LockSurface::prepareForGraphicsReset() noexcept {
  m_transitionCaptureTexture = {};
  m_wallpaperDirty = true;
}

void LockSurface::forceRepaintAfterResume() {
  invalidateSleepFrame();
  discardPendingFrameCallback();
  const bool exiting = m_transitionPhase == TransitionPhase::Exiting;
  cancelTransitionAnimation();
  if (exiting) {
    m_transitionPhase = TransitionPhase::ExitComplete;
    m_transitionProgress = 0.0F;
    notifyTransitionStateChanged();
  } else if (m_transitionPhase != TransitionPhase::Disabled && m_transitionPhase != TransitionPhase::ExitComplete) {
    m_transitionPhase = TransitionPhase::Stable;
    m_transitionProgress = 1.0F;
    notifyTransitionStateChanged();
  }
  syncTransitionCover();
  requestUpdate();
  requestRedraw();
}

void LockSurface::invalidateSleepFrame() {
  m_sleepFrameReady = false;
  if (m_sleepFrameCallback != nullptr) {
    wl_callback_destroy(m_sleepFrameCallback);
    m_sleepFrameCallback = nullptr;
  }
}

void LockSurface::render() {
  if (m_surface != nullptr
      && renderContext() != nullptr
      && renderTarget().isReady()
      && m_locked
      && !m_sleepFrameReady
      && m_sleepFrameCallback == nullptr
      && (m_transitionPhase == TransitionPhase::Disabled
          || m_transitionPhase == TransitionPhase::EnterEndpoint
          || m_transitionPhase == TransitionPhase::Stable)) {
    // This callback belongs to the uncovered buffer committed by this render, not an earlier animation frame.
    static const wl_callback_listener listener = {.done = &LockSurface::handleSleepFrameDone};
    m_sleepFrameCallback = wl_surface_frame(m_surface);
    if (m_sleepFrameCallback != nullptr) {
      wl_callback_add_listener(m_sleepFrameCallback, &listener, this);
    }
  }
  Surface::render();
}

void LockSurface::handleSleepFrameDone(void* data, wl_callback* callback, std::uint32_t /*callbackData*/) {
  auto* self = static_cast<LockSurface*>(data);
  if (callback != self->m_sleepFrameCallback) {
    return;
  }
  wl_callback_destroy(callback);
  self->m_sleepFrameCallback = nullptr;
  if (!self->m_locked
      || (self->m_transitionPhase != TransitionPhase::Disabled
          && self->m_transitionPhase != TransitionPhase::EnterEndpoint
          && self->m_transitionPhase != TransitionPhase::Stable)) {
    return;
  }
  self->m_sleepFrameReady = true;
  if (self->m_transitionPhase == TransitionPhase::EnterEndpoint) {
    self->m_transitionPhase = TransitionPhase::Stable;
    self->notifyTransitionStateChanged();
  }
  kLog.debug("lock surface ready for sleep output={}", self->m_outputKey);
  if (self->m_sleepReadyCallback) {
    self->m_sleepReadyCallback();
  }
}

bool LockSurface::wantsFrameDone() const {
  return m_transitionPhase == TransitionPhase::Cover || m_transitionPhase == TransitionPhase::FinalPrime;
}

void LockSurface::onFrameCallbackDone() {
  if (m_transitionPhase == TransitionPhase::Cover) {
    m_transitionPhase = TransitionPhase::FinalPrime;
    requestUpdate();
    return;
  }
  if (m_transitionPhase == TransitionPhase::FinalPrime) {
    m_transitionPhase = TransitionPhase::Ready;
    if (m_enterTransitionRequested) {
      beginEnterAnimation();
    }
    notifyTransitionStateChanged();
  }
}
