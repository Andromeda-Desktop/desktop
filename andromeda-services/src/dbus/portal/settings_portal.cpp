#include "dbus/portal/settings_portal.h"

#include "core/log.h"
#include "dbus/session_bus.h"

#include <chrono>
#include <map>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace {

  constexpr Logger kLog("settings-portal");

  const sdbus::ServiceName kBusName{"org.freedesktop.impl.portal.desktop.andromeda.shell"};
  const sdbus::ObjectPath kObjectPath{"/org/freedesktop/portal/desktop"};
  constexpr auto kInterface = "org.freedesktop.impl.portal.Settings";
  constexpr auto kAppearance = "org.freedesktop.appearance";
  constexpr auto kAndromeda = "org.andromeda.appearance";
  constexpr auto kWmPreferences = "org.gnome.desktop.wm.preferences";
  constexpr auto kInterfaceSettings = "org.gnome.desktop.interface";
  constexpr auto kPictureText = "org.andromeda.picture-text";
  constexpr auto kTheme = "theme";
  constexpr std::uint32_t kVersion = 2;

  using Values = SettingsPortal::Values;
  using Value = std::variant<std::uint32_t, double, std::string, std::array<double, 3>>;

  struct Setting {
    const char* ns;
    const char* key;
    Value (*get)(const Values&);
  };

  constexpr Setting kSettings[] = {
      {kAppearance, "color-scheme", [](const Values& v) -> Value { return v.colorScheme; }},
      {kAppearance, "accent-color", [](const Values& v) -> Value { return v.accent; }},
      {kAppearance, "contrast", [](const Values& v) -> Value { return v.contrast; }},
      {kAppearance, "reduced-motion", [](const Values& v) -> Value { return v.reducedMotion; }},
      {kAndromeda, "animation-speed", [](const Values& v) -> Value { return v.animationSpeed; }},
      {kAndromeda, "pure-black", [](const Values& v) -> Value { return v.pureBlack; }},
      {kAndromeda, "ui-scale", [](const Values& v) -> Value { return v.uiScale; }},
      {kAndromeda, "text-scale", [](const Values& v) -> Value { return v.textScale; }},
      {kAndromeda, "corner-radius-scale", [](const Values& v) -> Value { return v.cornerRadiusScale; }},
      {kAndromeda, "glass-tint", [](const Values& v) -> Value { return v.glassTint; }},
      {kAndromeda, "glass-blur", [](const Values& v) -> Value { return v.glassBlur; }},
      {kAndromeda, "glass-lens", [](const Values& v) -> Value { return v.glassLens; }},
      {kAndromeda, "window-glass-tint", [](const Values& v) -> Value { return v.windowGlassTint; }},
      {kAndromeda, "window-glass-blur", [](const Values& v) -> Value { return v.windowGlassBlur; }},
      {kAndromeda, "glass", [](const Values& v) -> Value { return v.glass; }},
      {kAndromeda, "frost", [](const Values& v) -> Value { return v.frost; }},
      {kAndromeda, "liquid", [](const Values& v) -> Value { return v.liquid; }},
      {kAndromeda, "reduce-transparency", [](const Values& v) -> Value { return v.reduceTransparency; }},
      {kAndromeda, "compositor-blur", [](const Values& v) -> Value { return v.compositorBlur; }},
      {kAndromeda, "glass-style", [](const Values& v) -> Value { return v.glassStyle; }},
      {kAndromeda, "edge-reflection", [](const Values& v) -> Value { return v.edgeReflection; }},
      {kAndromeda, "edge-reflection-strength", [](const Values& v) -> Value { return v.edgeReflectionStrength; }},
      {kAndromeda, "liquid-tint", [](const Values& v) -> Value { return v.liquidTint; }},
      {kAndromeda, "liquid-blur", [](const Values& v) -> Value { return v.liquidBlur; }},
      {kAndromeda, "language", [](const Values& v) -> Value { return v.language; }},
      {kAndromeda, "note-reminders", [](const Values& v) -> Value { return v.noteReminders; }},
      {kWmPreferences, "button-layout", [](const Values& v) -> Value { return v.buttonLayout; }},
      {kAndromeda, "window-button-style", [](const Values& v) -> Value { return v.buttonStyle; }},
      {kInterfaceSettings, "clock-format", [](const Values& v) -> Value { return v.clockFormat; }},
      {kPictureText, "keep-line-breaks", [](const Values& v) -> Value { return v.keepLineBreaks; }},
      {kPictureText, "select-in-viewer", [](const Values& v) -> Value { return v.selectInViewer; }},
  };

  static_assert(std::size(kSettings) <= 32, "SettingsPortal keeps one bit per key in a std::uint32_t");

  sdbus::Variant toVariant(const Value& value) {
    return std::visit(
        [](const auto& v) {
          if constexpr (std::is_same_v<std::decay_t<decltype(v)>, std::array<double, 3>>) {
            return sdbus::Variant{sdbus::Struct<double, double, double>{v[0], v[1], v[2]}};
          } else {
            return sdbus::Variant{v};
          }
        },
        value
    );
  }

  // A namespace pattern matches exactly, or as a prefix when it ends in '*'; no patterns means every namespace.
  bool wanted(const std::vector<std::string>& patterns, const std::string& ns) {
    if (patterns.empty()) {
      return true;
    }
    for (const std::string& pattern : patterns) {
      if (pattern == ns || (pattern.ends_with('*') && ns.starts_with(pattern.substr(0, pattern.size() - 1)))) {
        return true;
      }
    }
    return false;
  }

  bool inThemeTable(std::string_view ns) { return ns == kAppearance || ns == kAndromeda; }

} // namespace

SettingsPortal::SettingsPortal(SessionBus& bus)
    : m_bus(bus),
      m_instance(static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count()
      )) {
  m_object = sdbus::createObject(m_bus.connection(), kObjectPath);
  m_object
      ->addVTable(
          sdbus::registerMethod("ReadAll")
              .withInputParamNames("namespaces")
              .withOutputParamNames("value")
              .implementedAs([this](const std::vector<std::string>& namespaces) {
                std::map<std::string, std::map<std::string, sdbus::Variant>> all;
                for (const Setting& s : kSettings) {
                  if (wanted(namespaces, s.ns)) {
                    all[s.ns][s.key] = toVariant(s.get(m_published));
                  }
                }
                if (wanted(namespaces, kAndromeda)) {
                  all[kAndromeda][kTheme] = themeVariant();
                }
                return all;
              }),
          sdbus::registerMethod("Read")
              .withInputParamNames("namespace", "key")
              .withOutputParamNames("value")
              .implementedAs([this](const std::string& ns, const std::string& key) {
                if (ns == kAndromeda && key == kTheme) {
                  return themeVariant();
                }
                for (const Setting& s : kSettings) {
                  if (ns == s.ns && key == s.key) {
                    return toVariant(s.get(m_published));
                  }
                }
                throw sdbus::Error(
                    sdbus::Error::Name{"org.freedesktop.portal.Error.NotFound"}, "Requested setting not found"
                );
              }),
          sdbus::registerSignal("SettingChanged")
              .withParameters<std::string, std::string, sdbus::Variant>("namespace", "key", "value"),
          sdbus::registerProperty("version").withGetter([]() { return kVersion; })
      )
      .forInterface(kInterface);
  m_bus.connection().requestName(kBusName);
  kLog.info("serving {} as {}", kInterface, static_cast<const std::string&>(kBusName));
}

SettingsPortal::~SettingsPortal() {
  try {
    m_bus.connection().releaseName(kBusName);
  } catch (const sdbus::Error& e) {
    kLog.debug("release {} failed: {}", static_cast<const std::string&>(kBusName), e.what());
  }
}

void SettingsPortal::stage(std::string_view key) {
  for (std::size_t i = 0; i < std::size(kSettings); ++i) {
    if (key == kSettings[i].key) {
      m_stagedKeys |= 1U << i;
    }
  }
}

void SettingsPortal::setDark(bool dark) {
  m_staged.colorScheme = dark ? 1 : 2;
  stage("color-scheme");
}

void SettingsPortal::setPureBlack(bool pureBlack) {
  m_staged.pureBlack = pureBlack ? 1 : 0;
  stage("pure-black");
}

void SettingsPortal::setAccent(double r, double g, double b) {
  m_staged.accent = {r, g, b};
  stage("accent-color");
}

void SettingsPortal::setHighContrast(bool high) {
  m_staged.contrast = high ? 1 : 0;
  stage("contrast");
}

void SettingsPortal::setReducedMotion(bool reduce) {
  m_staged.reducedMotion = reduce ? 1 : 0;
  stage("reduced-motion");
}

void SettingsPortal::setAnimationSpeed(double speed) {
  m_staged.animationSpeed = speed;
  stage("animation-speed");
}

void SettingsPortal::setNoteReminders(bool on) {
  m_staged.noteReminders = on ? 1 : 0;
  stage("note-reminders");
}

void SettingsPortal::setLanguage(const std::string& language) {
  m_staged.language = language;
  stage("language");
}

void SettingsPortal::setButtonsLeft(bool left) {
  m_staged.buttonLayout = left ? "close,minimize,maximize:" : ":minimize,maximize,close";
  stage("button-layout");
}

void SettingsPortal::setButtonStyle(Style::WindowButtonStyle style) {
  m_staged.buttonStyle = Style::windowButtonStyleName(style);
  stage("window-button-style");
}

void SettingsPortal::setClock(bool hour24) {
  m_staged.clockFormat = hour24 ? "24h" : "12h";
  stage("clock-format");
}

void SettingsPortal::setScales(double uiScale, double textScale, double cornerRadiusScale) {
  m_staged.uiScale = uiScale;
  m_staged.textScale = textScale;
  m_staged.cornerRadiusScale = cornerRadiusScale;
  for (const char* key : {"ui-scale", "text-scale", "corner-radius-scale"}) {
    stage(key);
  }
}

void SettingsPortal::setGlass(const glass::Settings& settings, bool compositorBlur) {
  m_staged.glassTint = settings.tint;
  m_staged.glassBlur = settings.blur;
  m_staged.glassLens = settings.lens;
  m_staged.windowGlassTint = settings.windowTint;
  m_staged.windowGlassBlur = settings.windowBlur;
  m_staged.edgeReflection = settings.edgeReflection ? 1 : 0;
  m_staged.edgeReflectionStrength = settings.edgeReflectionStrength;
  m_staged.reduceTransparency = settings.reduceTransparency ? 1 : 0;
  m_staged.compositorBlur = compositorBlur ? 1 : 0;
  m_staged.glass = settings.windowTint;
  m_staged.frost = settings.windowBlur;
  m_staged.liquid = settings.lens;
  m_staged.glassStyle = static_cast<std::uint32_t>(glass::OldStyle::Liquid);
  m_staged.liquidTint = settings.windowTint;
  m_staged.liquidBlur = glass::oldLiquidBlur(settings.windowBlur);
  for (const char* key :
       {"glass-tint", "glass-blur", "glass-lens", "window-glass-tint", "window-glass-blur", "edge-reflection",
        "edge-reflection-strength", "reduce-transparency", "compositor-blur", "glass", "frost", "liquid", "glass-style",
        "liquid-tint", "liquid-blur"}) {
    stage(key);
  }
}

void SettingsPortal::setPictureText(bool keepLineBreaks, bool selectInViewer) {
  m_staged.keepLineBreaks = keepLineBreaks ? 1 : 0;
  m_staged.selectInViewer = selectInViewer ? 1 : 0;
  stage("keep-line-breaks");
  stage("select-in-viewer");
}

void SettingsPortal::publish() {
  if (m_staged == m_published && m_stagedKeys == m_publishedKeys) {
    return;
  }
  const Values previous = std::exchange(m_published, m_staged);
  const std::uint32_t newKeys = m_stagedKeys & ~std::exchange(m_publishedKeys, m_stagedKeys);
  ++m_generation;
  for (std::size_t i = 0; i < std::size(kSettings); ++i) {
    const Setting& s = kSettings[i];
    // A key outside the table has no other way to tell a running app that a restarted shell set the default.
    const bool first = !inThemeTable(s.ns) && (newKeys & (1U << i)) != 0;
    if (first || s.get(previous) != s.get(m_published)) {
      emitChanged(s.ns, s.key, toVariant(s.get(m_published)));
    }
  }
  emitChanged(kAndromeda, kTheme, themeVariant());
}

sdbus::Variant SettingsPortal::themeVariant() const {
  std::map<std::string, std::map<std::string, sdbus::Variant>> byNamespace;
  for (std::size_t i = 0; i < std::size(kSettings); ++i) {
    const Setting& s = kSettings[i];
    if ((m_publishedKeys & (1U << i)) != 0 && inThemeTable(s.ns)) {
      byNamespace[s.ns][s.key] = toVariant(s.get(m_published));
    }
  }
  std::map<std::string, sdbus::Variant> theme;
  theme["instance"] = sdbus::Variant{m_instance};
  theme["generation"] = sdbus::Variant{m_generation};
  for (auto& [ns, values] : byNamespace) {
    theme[ns] = sdbus::Variant{std::move(values)};
  }
  return sdbus::Variant{std::move(theme)};
}

void SettingsPortal::emitChanged(const char* ns, const char* key, const sdbus::Variant& value) {
  m_object->emitSignal("SettingChanged").onInterface(kInterface).withArguments(std::string(ns), std::string(key), value);
}
