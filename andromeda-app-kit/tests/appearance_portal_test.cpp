// Runs under dbus-run-session (meson.build): the shell's SettingsPortal and an app's Appearance on one private bus.
#include "app/appearance.h"
#include "dbus/portal/settings_portal.h"
#include "dbus/session_bus.h"
#include "protocols/pure_black.h"
#include "render/animation/motion_service.h"
#include "render/scene/node.h"
#include "i18n/i18n_service.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <sdbus-c++/sdbus-c++.h>

#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <print>
#include <string>
#include <thread>
#include <utility>

namespace {
  int g_failures = 0;

  template <typename F> bool pumpUntil(SessionBus& shell, SessionBus& app, F done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
      if (std::chrono::steady_clock::now() > until) {
        return false;
      }
      shell.processPendingEvents();
      app.processPendingEvents();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
  }

  void expectCorner(SessionBus& shell, SessionBus& app, float want, const char* what) {
    if (!pumpUntil(shell, app, [want] { return Style::cornerRadiusScale() == want; })) {
      std::println(stderr, "appearance_portal_test: {}: corner scale {}, want {}", what, Style::cornerRadiusScale(), want);
      ++g_failures;
    }
  }

  // Rulebook §4.3: the dark view sits on black, the dark card keeps its L* distance from view, light never changes.
  void expectPureBlack(const char* what) {
    const Palette dark = tokenPalette(false);
    const auto lstar = [](const Color& c) { return pure_black::lightness(c.r, c.g, c.b); };
    const double cardLstar = lstar(dark.card) - lstar(dark.view);
    const Palette& live = paletteForTone(PaletteTone::Dark);
    if (!(live.view == rgba(0.0F, 0.0F, 0.0F, dark.view.a)) || std::abs(lstar(live.card) - cardLstar) > 0.5
        || !(paletteForTone(PaletteTone::Light).view == tokenPalette(true).view)) {
      std::println(stderr, "appearance_portal_test: {} did not apply", what);
      ++g_failures;
    }
  }
} // namespace

int main() {
  SessionBus shellBus;
  auto portal = std::make_unique<SettingsPortal>(shellBus);
  portal->setScales(1.0, 1.0, 1.5);
  portal->publish();

  SessionBus appBus;
  int changes = 0;
  Appearance appearance(appBus, [&changes] { ++changes; });
  expectCorner(shellBus, appBus, 1.5F, "an app that starts reads the shell's corner scale");

  const int before = changes;
  portal->setScales(1.0, 1.0, 0.5);
  portal->publish();
  expectCorner(shellBus, appBus, 0.5F, "a live change reaches a running app");
  if (changes == before) {
    std::println(stderr, "appearance_portal_test: a corner scale change did not rebuild the windows");
    ++g_failures;
  }

  for (const auto& [layout, left] : {std::pair{"close,minimize,maximize:", true}, std::pair{":minimize,maximize,close", false},
                                     std::pair{"appmenu:close", false}, std::pair{"close", false}, std::pair{"", false}}) {
    if (Style::buttonLayoutLeft(layout) != left) {
      std::println(stderr, "appearance_portal_test: button-layout '{}' read as left {}", layout, !left);
      ++g_failures;
    }
  }
  const int beforeButtons = changes;
  portal->setButtonsLeft(true);
  portal->publish();
  if (!pumpUntil(shellBus, appBus, [] { return Style::windowButtonsLeft(); }) || changes == beforeButtons) {
    std::println(stderr, "appearance_portal_test: window buttons on the left did not reach the app or rebuild it");
    ++g_failures;
  }
  portal->setButtonsLeft(false);
  portal->publish();
  if (!pumpUntil(shellBus, appBus, [] { return !Style::windowButtonsLeft(); })) {
    std::println(stderr, "appearance_portal_test: window buttons back on the right did not reach the app");
    ++g_failures;
  }

  const int beforeStyle = changes;
  portal->setButtonStyle(Style::WindowButtonStyle::Macos);
  portal->publish();
  if (!pumpUntil(shellBus, appBus, [] { return Style::windowButtonStyle() == Style::WindowButtonStyle::Macos; })
      || changes == beforeStyle) {
    std::println(stderr, "appearance_portal_test: the window button style did not reach the app or rebuild it");
    ++g_failures;
  }

  const int beforeClock = changes;
  portal->setClock(false);
  portal->publish();
  if (!pumpUntil(shellBus, appBus, [&appearance] { return !appearance.hour24(); }) || changes == beforeClock) {
    std::println(stderr, "appearance_portal_test: the shell's 12-hour clock did not reach the app or rebuild it");
    ++g_failures;
  }
  SessionBus lateBus;
  Appearance late(lateBus, [] {});
  if (!pumpUntil(shellBus, lateBus, [&late] { return !late.hour24(); })) {
    std::println(stderr, "appearance_portal_test: an app that starts did not read the 12-hour clock");
    ++g_failures;
  }
  if (!pumpUntil(shellBus, lateBus, [&late] { return late.ready(); })) {
    std::println(stderr, "appearance_portal_test: an app that starts never knew it had the shell's values");
    ++g_failures;
  }

  // The compositor named a scale: it holds from the start, and the portal's does not count, now or later.
  SessionBus namedBus;
  Appearance named(namedBus, [] {}, 1.25);
  if (named.uiScale() != 1.25F || !pumpUntil(shellBus, namedBus, [&named] { return named.ready(); })) {
    std::println(stderr, "appearance_portal_test: the compositor's scale is not there from the start");
    ++g_failures;
  }
  portal->setScales(1.4, 1.0, 0.5);
  portal->setNoteReminders(true);
  portal->publish();
  if (!pumpUntil(shellBus, namedBus, [&named] { return named.noteReminders(); }) || named.uiScale() != 1.25F
      || !pumpUntil(shellBus, lateBus, [&late] { return late.uiScale() == 1.4F; })) {
    std::println(stderr, "appearance_portal_test: the portal's scale counts beside the compositor's, or not alone");
    ++g_failures;
  }
  late.setUiScale(1.5);
  if (late.uiScale() != 1.5F) {
    std::println(stderr, "appearance_portal_test: a scale the compositor names later does not take over");
    ++g_failures;
  }
  portal->setScales(1.0, 1.0, 0.5);
  portal->setNoteReminders(false);
  portal->publish();
  portal->setClock(true);
  portal->publish();
  if (!pumpUntil(shellBus, appBus, [&appearance] { return appearance.hour24(); })) {
    std::println(stderr, "appearance_portal_test: the 24-hour clock did not come back");
    ++g_failures;
  }

  for (const bool reminds : {true, false}) {
    const int beforeReminders = changes;
    portal->setNoteReminders(reminds);
    portal->publish();
    if (!pumpUntil(shellBus, appBus, [&appearance, reminds] { return appearance.noteReminders() == reminds; })
        || changes == beforeReminders) {
      std::println(stderr, "appearance_portal_test: note reminders {} did not reach the app or rebuild it", reminds);
      ++g_failures;
    }
  }

  portal->setScales(1.0, 1.0, 3.0);
  portal->publish();
  expectCorner(shellBus, appBus, 2.0F, "a value above the range clamps to 2");

  const int beforeLanguage = changes;
  portal->setLanguage("de");
  portal->publish();
  if (!pumpUntil(shellBus, appBus, [] { return i18n::Service::instance().requestedLanguage() == "de"; })
      || changes == beforeLanguage) {
    std::println(
        stderr, "appearance_portal_test: the shell language did not reach the app (requested '{}')",
        i18n::Service::instance().requestedLanguage()
    );
    ++g_failures;
  }

  // One published batch of several keys is one generation: the windows rebuild once and take every value.
  const int beforeBatch = changes;
  portal->setScales(1.0, 1.0, 0.75);
  portal->setHighContrast(true);
  portal->setPureBlack(true);
  portal->setLanguage("fr");
  portal->publish();
  if (!pumpUntil(shellBus, appBus, [] { return i18n::Service::instance().requestedLanguage() == "fr"; })) {
    std::println(stderr, "appearance_portal_test: the batch did not reach the app");
    ++g_failures;
  }
  // A later batch arrives after every signal of this one, so the count below is final.
  portal->setLanguage("it");
  portal->publish();
  if (!pumpUntil(shellBus, appBus, [] { return i18n::Service::instance().requestedLanguage() == "it"; })) {
    std::println(stderr, "appearance_portal_test: the marker batch did not reach the app");
    ++g_failures;
  }
  if (changes != beforeBatch + 2) {
    std::println(stderr, "appearance_portal_test: two batches rebuilt the windows {} times, want 2", changes - beforeBatch);
    ++g_failures;
  }
  if (Style::cornerRadiusScale() != 0.75F || !(palette.label2 == palette.label1)) {
    std::println(stderr, "appearance_portal_test: the batch's corner scale or high contrast did not apply");
    ++g_failures;
  }
  expectPureBlack("the batch's pure black");

  const auto& motion = MotionService::instance();
  portal->setAnimationSpeed(1.5);
  portal->publish();
  if (!pumpUntil(shellBus, appBus, [&motion] { return motion.enabled() && motion.speed() == 1.5F; })) {
    std::println(stderr, "appearance_portal_test: the animation speed is {}, want 1.5", motion.speed());
    ++g_failures;
  }
  portal->setAnimationSpeed(0.0);
  portal->publish();
  if (!pumpUntil(shellBus, appBus, [&motion] { return !motion.enabled(); }) || !appearance.holdMotion()) {
    std::println(stderr, "appearance_portal_test: animations stayed on after the shell turned them off");
    ++g_failures;
  }

  // A restarted shell counts its generations from 1 again and has set only the scheme so far: the app takes the new
  // scheme and keeps the values the new shell has not set yet.
  portal->setClock(false);
  portal->publish();
  if (!pumpUntil(shellBus, appBus, [&appearance] { return !appearance.hour24(); })) {
    std::println(stderr, "appearance_portal_test: the 12-hour clock did not reach the app before the restart");
    ++g_failures;
  }
  portal.reset();
  SessionBus restartBus;
  SettingsPortal restarted(restartBus);
  restarted.setDark(false);
  restarted.setClock(true);
  restarted.publish();
  if (!pumpUntil(restartBus, appBus, [&appearance] { return appearance.hour24(); })) {
    std::println(stderr, "appearance_portal_test: the restarted shell's 24-hour clock did not reach the app");
    ++g_failures;
  }
  if (!pumpUntil(restartBus, appBus, [] { return isResolvedLightTheme(); })) {
    std::println(stderr, "appearance_portal_test: the restarted shell's scheme did not reach the app");
    ++g_failures;
  }
  if (Style::cornerRadiusScale() != 0.75F || i18n::Service::instance().requestedLanguage() != "it") {
    std::println(stderr, "appearance_portal_test: the restarted shell reset values it has not set");
    ++g_failures;
  }
  expectPureBlack("pure black after a shell restart");
  if (Style::windowButtonStyle() != Style::WindowButtonStyle::Macos) {
    std::println(stderr, "appearance_portal_test: a shell restart lost the window button style");
    ++g_failures;
  }
  restarted.setButtonStyle(Style::WindowButtonStyle::Windows);
  restarted.publish();
  if (!pumpUntil(restartBus, appBus, [] { return Style::windowButtonStyle() == Style::WindowButtonStyle::Windows; })) {
    std::println(stderr, "appearance_portal_test: the restarted shell's window button style did not reach the app");
    ++g_failures;
  }

  // The shell's sliders reach apps, and the old keys an installed older app reads follow them.
  const glass::Settings sliders{.tint = 0.6F, .blur = 0.75F, .lens = 0.9F, .windowTint = 0.8F, .windowBlur = 0.5F};
  restarted.setGlass(sliders, true);
  restarted.publish();
  if (!pumpUntil(restartBus, appBus, [&sliders] {
        return Style::glassMaterial(glass::Kind::Sheet, PaletteTone::Dark)
                == glass::material(glass::Kind::Sheet, sliders, false)
            && Style::glassMaterial(glass::Kind::Shape, PaletteTone::Dark)
                == glass::material(glass::Kind::Shape, sliders, false);
      })) {
    std::println(stderr, "appearance_portal_test: the shell's glass sliders did not reach the app");
    ++g_failures;
  }
  auto backend = sdbus::createProxy(
      appBus.connection(), sdbus::ServiceName{"org.freedesktop.impl.portal.desktop.andromeda.shell"},
      sdbus::ObjectPath{"/org/freedesktop/portal/desktop"}
  );
  const auto readNumber = [&](const std::string& key, const std::string& ns = "org.andromeda.appearance") {
    std::optional<double> value;
    backend->callMethodAsync("Read")
        .onInterface("org.freedesktop.impl.portal.Settings")
        .withArguments(ns, key)
        .uponReplyInvoke([&value](std::optional<sdbus::Error> error, const sdbus::Variant& raw) {
          if (!error.has_value()) {
            value = raw.containsValueOfType<std::uint32_t>() ? raw.get<std::uint32_t>() : raw.get<double>();
          }
        });
    (void)pumpUntil(restartBus, appBus, [&value] { return value.has_value(); });
    return value.value_or(-1.0);
  };
  for (const auto& [key, want] : {std::pair{"glass-style", 1.0}, std::pair{"liquid-tint", 0.8},
                                  std::pair{"liquid-blur", glass::oldLiquidBlur(0.5)}, std::pair{"glass", 0.8},
                                  std::pair{"frost", 0.5}, std::pair{"liquid", 0.9}}) {
    if (const double got = readNumber(key); std::abs(got - want) > 1e-6) {
      std::println(stderr, "appearance_portal_test: old key {} is {}, want {}", key, got, want);
      ++g_failures;
    }
  }

  restarted.setPictureText(false, true);
  restarted.publish();
  for (const auto& [key, want] : {std::pair{"keep-line-breaks", 0.0}, std::pair{"select-in-viewer", 1.0}}) {
    if (const double got = readNumber(key, "org.andromeda.picture-text"); got != want) {
      std::println(stderr, "appearance_portal_test: {} is {}, want {}", key, got, want);
      ++g_failures;
    }
  }

  // A present frontend may filter out button-layout. Read the saved backend value on app startup.
  restarted.setButtonsLeft(true);
  restarted.publish();
  SessionBus frontendBus(sdbus::ServiceName{"org.freedesktop.portal.Desktop"});
  auto frontend = sdbus::createObject(frontendBus.connection(), sdbus::ObjectPath{"/org/freedesktop/portal/desktop"});
  bool sawButtonLayoutRead = false;
  frontend->addVTable(sdbus::registerMethod("Read").implementedAs(
      [&sawButtonLayoutRead](const std::string& ns, const std::string& key) -> sdbus::Variant {
        if (ns == "org.gnome.desktop.wm.preferences" && key == "button-layout") {
          sawButtonLayoutRead = true;
        }
        throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.portal.Error.NotFound"}, "Setting not exported");
      })).forInterface("org.freedesktop.portal.Settings");
  SessionBus freshAppBus;
  Appearance freshAppearance(freshAppBus, [] {});
  if (!pumpUntil(restartBus, freshAppBus, [&] {
        frontendBus.processPendingEvents();
        return sawButtonLayoutRead && Style::windowButtonsLeft();
      })) {
    std::println(stderr, "appearance_portal_test: startup didn't fall back after frontend NotFound for button-layout");
    ++g_failures;
  }
  // A shell without the table: ready once every single key has answered.
  if (!pumpUntil(restartBus, freshAppBus, [&] {
        frontendBus.processPendingEvents();
        return freshAppearance.ready();
      })) {
    std::println(stderr, "appearance_portal_test: the single keys never all answered");
    ++g_failures;
  }

  // An older shell publishes only the old keys: the app takes the sliders that look the same.
  frontend.reset();
  frontend = sdbus::createObject(frontendBus.connection(), sdbus::ObjectPath{"/org/freedesktop/portal/desktop"});
  frontend->addVTable(sdbus::registerMethod("Read").implementedAs(
      [](const std::string& ns, const std::string& key) -> sdbus::Variant {
        if (ns == "org.andromeda.appearance") {
          if (key == "glass-style") {
            return sdbus::Variant{std::uint32_t{0}};
          }
          if (key == "glass") {
            return sdbus::Variant{0.8};
          }
          if (key == "frost") {
            return sdbus::Variant{0.6};
          }
          if (key == "liquid") {
            return sdbus::Variant{0.7};
          }
        }
        throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.portal.Error.NotFound"}, "Setting not exported");
      })).forInterface("org.freedesktop.portal.Settings");
  const glass::Settings converted{.tint = 0.9F, .blur = 0.3F, .lens = 0.7F, .windowTint = 0.8F, .windowBlur = 0.6F};
  SessionBus oldAppBus;
  Appearance oldAppearance(oldAppBus, [] {});
  if (!pumpUntil(frontendBus, oldAppBus, [&converted] {
        return Style::glassMaterial(glass::Kind::Sheet, PaletteTone::Dark)
                == glass::material(glass::Kind::Sheet, converted, false)
            && Style::glassMaterial(glass::Kind::Shape, PaletteTone::Dark)
                == glass::material(glass::Kind::Shape, converted, false);
      })) {
    std::println(stderr, "appearance_portal_test: an older shell's glass keys did not convert");
    ++g_failures;
  }

  for (const auto& [name, style] : {std::pair{"windows", Style::WindowButtonStyle::Windows},
                                    std::pair{"gtk", Style::WindowButtonStyle::Andromeda}}) {
    frontend->emitSignal("SettingChanged")
        .onInterface("org.freedesktop.portal.Settings")
        .withArguments(std::string("org.andromeda.appearance"), std::string("window-button-style"),
                       sdbus::Variant{std::string(name)});
    if (!pumpUntil(frontendBus, oldAppBus, [style] { return Style::windowButtonStyle() == style; })) {
      std::println(stderr, "appearance_portal_test: window button style '{}' was not read", name);
      ++g_failures;
    }
  }
  return g_failures == 0 ? 0 : 1;
}
