#include "lockscreen/lockscreen_settings.h"

#include "config/config_types.h"
#include "config/schema/ranges.h"
#include "lockscreen/lockscreen_settings_schema.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

using namespace andromeda::config::schema;

const LockscreenConfig& lockscreenSettings(const Config& config) { return config.features.get<LockscreenConfig>(); }

bool isLockScreenEnabled(const Config& config) { return lockscreenSettings(config).enabled; }

bool shouldLockBeforeSuspend(const Config& config) {
  const LockscreenConfig& lockscreen = lockscreenSettings(config);
  return lockscreen.enabled && lockscreen.lockBeforeSuspend;
}

bool unlockFades(const LockscreenConfig& config) {
  const std::vector<LockscreenTransition>& chosen = config.transitions;
  const auto has = [&](LockscreenTransition effect) { return std::ranges::contains(chosen, effect); };
  return !chosen.empty()
      && (std::ranges::all_of(chosen, [](LockscreenTransition effect) { return effect == LockscreenTransition::Fade; })
          || std::ranges::all_of(LockscreenConfig{}.transitions, has));
}

bool shouldLockAfterScreenOff(const Config& config) {
  const LockscreenConfig& lockscreen = lockscreenSettings(config);
  return lockscreen.enabled && lockscreen.lockAfterScreenOff;
}

namespace {
  const Schema<LockSaverConfig>& lockSaverSchema() {
    const auto row = [](std::string_view label, std::string_view tags, RowSpec::Kind kind = RowSpec::Kind::Toggle) {
      return RowSpec{.kind = kind, .section = "security", .group = "screensaver", .label = label, .tags = tags};
    };
    static const Schema<LockSaverConfig> s = {
        enumField(
            &LockSaverConfig::play, "play", kLockSaverPlays,
            [&] {
              RowSpec play =
                  row("lockscreen.screensaver-play", "lock screen saver screensaver idle animated",
                      RowSpec::Kind::Select);
              play.segmented = true;
              return play;
            }()
        ),
        field(
            &LockSaverConfig::minutes, "minutes", Range<std::int64_t>{1, 60},
            row("lockscreen.screensaver-minutes", "lock screen saver screensaver time screen off",
                RowSpec::Kind::Stepper)
        ),
        pathStringField(&LockSaverConfig::picture, "picture"),
        field(
            &LockSaverConfig::clock, "clock",
            row("lockscreen.screensaver-clock", "lock screen saver screensaver clock time")
        ),
    };
    return s;
  }
} // namespace

const Schema<LockSaverConfig>& lockSaverRowsSchema() { return lockSaverSchema(); }

const Schema<LockscreenConfig>& lockscreenSettingsSchema() {
  const auto lock = [](std::string_view label, std::string_view tags, RowSpec::Kind kind = RowSpec::Kind::Toggle) {
    return RowSpec{.kind = kind, .section = "security", .group = "lock-screen", .label = label, .tags = tags};
  };
  const auto needing = [](RowSpec row, RowSpec::Needs sensor) {
    row.hideWithout = sensor;
    return row;
  };
  const auto lockSelect = [&](std::string_view label, std::string_view tags, std::vector<RowSpec::Choice> choices,
                              bool segmented = false) {
    auto row = lock(label, tags, RowSpec::Kind::Select);
    row.segmented = segmented;
    row.choices = std::move(choices);
    return row;
  };
  static const Schema<LockscreenConfig> s = {
      field(
          &LockscreenConfig::enabled, "enabled",
          RowSpec{.section = "security", .group = "lock-screen", .label = "lockscreen.enabled", .tags = "lock screen session"}
      ),
      field(
          &LockscreenConfig::lockBeforeSuspend, "lock_before_suspend",
          lock("lockscreen.lock-before-suspend", "lock screen before suspend sleep lid close prepareforsleep")
      ),
      field(
          &LockscreenConfig::lockAfterScreenOff, "lock_after_screen_off",
          lock("lockscreen.lock-after-screen-off", "lock screen password after screen off blank idle dpms wake")
      ),
      field(&LockscreenConfig::dnd, "dnd", lock("lockscreen.dnd", "lock screen do not disturb dnd notifications")),
      field(
          &LockscreenConfig::gracePeriodSeconds, "grace_period_seconds", Range<std::int64_t>{0, 60},
          lock(
              "lockscreen.grace-period", "lock screen grace period passwordless unlock keypress mouse movement",
              RowSpec::Kind::Stepper
          )
      ),
      field(
          &LockscreenConfig::fingerprint, "fingerprint",
          needing(lock("lockscreen.fingerprint", "lock screen fingerprint fprintd biometric"), RowSpec::Needs::Fingerprint)
      ),
      field(
          &LockscreenConfig::face, "face",
          needing(lock("lockscreen.face", "lock screen face unlock camera gaze biometric"), RowSpec::Needs::Face)
      ),
      field(
          &LockscreenConfig::faceOnRequest, "face_on_request",
          needing(
              lock("lockscreen.face-on-request", "lock screen face unlock tap request camera privacy"),
              RowSpec::Needs::Face
          )
      ),
      field(
          &LockscreenConfig::theme, "theme",
          lockSelect(
              "lockscreen.theme", "lock screen style ryoku andromeda classic look theme",
              {{"andromeda", "settings.schema.lockscreen.theme.andromeda"},
               {"ryoku", "settings.schema.lockscreen.theme.ryoku"}},
              true
          )
      ),
      field(
          &LockscreenConfig::layout, "layout",
          lockSelect(
              "lockscreen.layout", "lock screen layout picture depth centered glance split minimal",
              {{"picture", "settings.schema.lockscreen.layout.picture"},
               {"centered", "settings.schema.lockscreen.layout.centered"},
               {"glance", "settings.schema.lockscreen.layout.glance"},
               {"split", "settings.schema.lockscreen.layout.split"},
               {"minimal", "settings.schema.lockscreen.layout.minimal"}}
          )
      ),
      field(&LockscreenConfig::placed, "placed"),
      field(
          &LockscreenConfig::notificationContent, "notification_content",
          lockSelect(
              "lockscreen.notification-content", "lock screen notification content privacy preview",
              {{"hidden", "settings.schema.lockscreen.notification-content.hidden"},
               {"shown", "settings.schema.lockscreen.notification-content.shown"}}
          )
      ),
      field(
          &LockscreenConfig::ownerMessage, "owner_message",
          lock("lockscreen.owner-message", "lock screen owner message lost found contact", RowSpec::Kind::Text)
      ),
      field(
          &LockscreenConfig::logo, "logo",
          lock("lockscreen.logo", "lock screen andromeda logo animation wake")
      ),
      field(
          &LockscreenConfig::logoOnLogin, "logo_on_login",
          lock("lockscreen.logo-on-login", "login screen andromeda logo animation startup boot greeter")
      ),
      field(
          &LockscreenConfig::eye, "eye",
          lock("lockscreen.eye", "lock screen andromeda eye peek animation mascot password typing")
      ),
      field(
          &LockscreenConfig::greeting, "greeting",
          lock("lockscreen.greeting", "lock screen greeting hello welcome text animation")
      ),
      field(
          &LockscreenConfig::greetingText, "greeting_text",
          lock("lockscreen.greeting-text", "lock screen greeting hello welcome text", RowSpec::Kind::Text)
      ),
      field(
          &LockscreenConfig::greetingFont, "greeting_font",
          lockSelect(
              "lockscreen.greeting-font", "lock screen greeting font handwriting script",
              {{"flowing", "settings.schema.lockscreen.greeting-font.flowing"},
               {"handwritten", "settings.schema.lockscreen.greeting-font.handwritten"},
               {"elegant", "settings.schema.lockscreen.greeting-font.elegant"},
               {"brush", "settings.schema.lockscreen.greeting-font.brush"},
               {"serif", "settings.schema.lockscreen.greeting-font.serif"},
               {"rounded", "settings.schema.lockscreen.greeting-font.rounded"},
               {"clock", "settings.schema.lockscreen.greeting-font.clock"}}
          )
      ),
      field(
          &LockscreenConfig::greetingAnimation, "greeting_animation",
          lockSelect(
              "lockscreen.greeting-animation", "lock screen greeting animation write rise blur type shimmer",
              {{"write", "settings.schema.lockscreen.greeting-animation.write"},
               {"rise", "settings.schema.lockscreen.greeting-animation.rise"},
               {"blur", "settings.schema.lockscreen.greeting-animation.blur"},
               {"type", "settings.schema.lockscreen.greeting-animation.type"},
               {"shimmer", "settings.schema.lockscreen.greeting-animation.shimmer"}}
          )
      ),
      field(
          &LockscreenConfig::greetingAfter, "greeting_after",
          lockSelect(
              "lockscreen.greeting-after", "lock screen greeting stay fade",
              {{"stay", "settings.schema.lockscreen.greeting-after.stay"},
               {"fade", "settings.schema.lockscreen.greeting-after.fade"}},
              true
          )
      ),
      field(
          &LockscreenConfig::greetingOnStartup, "greeting_on_startup",
          lock("lockscreen.greeting-on-startup", "lock screen greeting startup login boot")
      ),
      field(
          &LockscreenConfig::greetingOnWake, "greeting_on_wake",
          lock("lockscreen.greeting-on-wake", "lock screen greeting wake sleep resume")
      ),
      field(
          &LockscreenConfig::greetingOnLock, "greeting_on_lock",
          lock("lockscreen.greeting-on-lock", "lock screen greeting every lock idle")
      ),
      field(
          &LockscreenConfig::clockStyle, "clock_style",
          [&] {
            auto row = lock("lockscreen.clock-style", "lock screen clock style font", RowSpec::Kind::Select);
            row.options = RowSpec::Options::ClockStyles;
            return row;
          }()
      ),
      field(&LockscreenConfig::clockSize, "clock_size"),
      field(&LockscreenConfig::clockPlace, "clock_place"),
      retiredField<LockscreenConfig>("clock_format_24h"),
      field(&LockscreenConfig::clockSeconds, "clock_seconds"),
      field(&LockscreenConfig::clockStacked, "clock_stacked"),
      field(&LockscreenConfig::clockDepth, "clock_depth"),
      field(&LockscreenConfig::clockWeight, "clock_weight", Range<std::int64_t>{0, 1000}),
      field(&LockscreenConfig::clockWidth, "clock_width", Range<std::int64_t>{0, 200}),
      field(&LockscreenConfig::clockRound, "clock_round", Range<std::int64_t>{-1, 100}),
      field(&LockscreenConfig::clockSlant, "clock_slant", Range<std::int64_t>{0, 15}),
      field(&LockscreenConfig::clockMaterial, "clock_material"),
      field(&LockscreenConfig::clockFrost, "clock_frost", Range<std::int64_t>{0, 100}),
      field(&LockscreenConfig::clockColor, "clock_color"),
      field(&LockscreenConfig::clockMotion, "clock_motion"),
      field(&LockscreenConfig::looks, "looks"),
      field(&LockscreenConfig::lookBefore, "look_before"),
      field(&LockscreenConfig::desktopLookBefore, "desktop_look_before"),
      field(&LockscreenConfig::widgets, "widgets"),
      field(&LockscreenConfig::bottomSlot, "bottom_slot"),
      field(
          &LockscreenConfig::allowEmptyPassword, "allow_empty_password",
          lock("lockscreen.allow-empty-password", "lock screen empty password security key pam")
      ),
      enumArrayField(
          &LockscreenConfig::transitions, "transition", kLockscreenTransitions, std::optional<LockscreenTransition>{}
      ),
      field(
          &LockscreenConfig::blurIntensity, "blur_intensity", kUnitRange,
          lock("lockscreen.blur-intensity", "lock screen blur", RowSpec::Kind::Slider)
      ),
      field(
          &LockscreenConfig::tintIntensity, "tint_intensity", kUnitRange,
          lock("lockscreen.tint-intensity", "lock screen tint", RowSpec::Kind::Slider)
      ),
      pathStringField(&LockscreenConfig::wallpaper, "wallpaper"),
      pathStringField(&LockscreenConfig::wallpaperDirectory, "wallpaper_directory"),
      field(&LockscreenConfig::wallpaperOutputs, "wallpaper_outputs"),
      subTable(&LockscreenConfig::screensaver, "screensaver", lockSaverSchema()),
  };
  return s;
}

const andromeda::config::FeatureSettings& lockscreenFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<LockscreenConfig>(
      andromeda::config::RootPlace::AfterStore, "lockscreen", lockscreenSettingsSchema()
  );
  return feature;
}

bool showsPlacedWidgets(const LockscreenConfig& lock) { return lock.placed || lock.layout == "custom"; }
