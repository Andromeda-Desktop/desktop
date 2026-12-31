#include "app/appearance.h"

#include "core/log.h"
#include "i18n/i18n_service.h"
#include "protocols/bus_names.h"
#include "render/animation/motion_service.h"
#include "dbus/session_bus.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <sdbus-c++/sdbus-c++.h>

#include <algorithm>
#include <map>

namespace {
  constexpr Logger kLog("appearance");
  const sdbus::ServiceName kPortal{busname::kPortalFrontend};
  const sdbus::ServiceName kBackend{"org.freedesktop.impl.portal.desktop.andromeda.shell"};
  const sdbus::ObjectPath kPath{"/org/freedesktop/portal/desktop"};
  constexpr auto kPortalSettings = "org.freedesktop.portal.Settings";
  constexpr auto kBackendSettings = "org.freedesktop.impl.portal.Settings";
  constexpr auto kNamespace = "org.freedesktop.appearance";
  constexpr auto kAndromeda = "org.andromeda.appearance";
  constexpr auto kTheme = "theme";
  constexpr auto kWmPreferences = "org.gnome.desktop.wm.preferences";
  constexpr auto kButtonLayout = "button-layout";
  constexpr auto kInterfaceSettings = "org.gnome.desktop.interface";
  constexpr auto kClockFormat = "clock-format";
  constexpr auto kPowerMonitor = "org.freedesktop.portal.PowerProfileMonitor";
  constexpr auto kPowerSaverProperty = "power-saver-enabled";
  constexpr std::uint32_t kPreferLight = 2; // color-scheme: 0 no preference, 1 dark, 2 light

  // The frontend's Read wraps the value in one more variant; ReadOne and the backend do not.
  sdbus::Variant unwrap(sdbus::Variant v) {
    while (v.containsValueOfType<sdbus::Variant>()) {
      v = v.get<sdbus::Variant>();
    }
    return v;
  }
} // namespace

Appearance::Appearance(SessionBus& bus, std::function<void()> changed, std::optional<double> uiScale)
    : m_bus(bus), m_changed(std::move(changed)), m_uiScale(uiScale.value_or(1.0)), m_portalUiScale(!uiScale) {
  m_applied.uiScale = m_uiScale;
  const auto onChanged = [this](bool backend) {
    return [this, backend](const std::string& ns, const std::string& key, const sdbus::Variant& raw) {
      onSettingChanged(backend, ns, key, unwrap(raw));
    };
  };
  try {
    m_portal = sdbus::createProxy(m_bus.connection(), kPortal, kPath);
    m_portal->uponSignal("SettingChanged").onInterface(kPortalSettings).call(onChanged(false));
    m_backend = sdbus::createProxy(m_bus.connection(), kBackend, kPath);
    m_backend->uponSignal("SettingChanged").onInterface(kBackendSettings).call(onChanged(true));
    m_power = sdbus::createProxy(m_bus.connection(), kPortal, kPath);
    m_power->uponSignal("PropertiesChanged")
        .onInterface("org.freedesktop.DBus.Properties")
        .call([this](const std::string& iface, const std::map<std::string, sdbus::Variant>& changed,
                     const std::vector<std::string>& /*invalidated*/) {
          if (const auto it = changed.find(kPowerSaverProperty); iface == kPowerMonitor && it != changed.end()
                                                                   && it->second.containsValueOfType<bool>()) {
            m_powerSaver = it->second.get<bool>();
            apply();
          }
        });
    const auto onOwner = [this](const std::string& /*name*/, const std::string& /*oldOwner*/,
                                const std::string& newOwner) {
      if (!newOwner.empty()) {
        refresh();
      }
    };
    m_portalOwner = NameOwnerWatch::changes(m_bus.connection(), kPortal, onOwner);
    m_backendOwner = NameOwnerWatch::changes(m_bus.connection(), kBackend, onOwner);
  } catch (const sdbus::Error& e) {
    kLog.warn("settings portal: {}", e.getMessage());
    m_source = Keys{};
    return;
  }
  refresh();
}

Appearance::~Appearance() = default;

void Appearance::refresh() {
  const auto* table = std::get_if<Table>(&m_source);
  read(table != nullptr && table->backend);
  readOwn(false, kWmPreferences, kButtonLayout);
  readOwn(false, kInterfaceSettings, kClockFormat);
  readPowerSaver();
}

void Appearance::readPowerSaver() {
  m_power->callMethodAsync("Get")
      .onInterface("org.freedesktop.DBus.Properties")
      .withArguments(std::string(kPowerMonitor), std::string(kPowerSaverProperty))
      .uponReplyInvoke([this, alive = std::weak_ptr<bool>(m_alive)](std::optional<sdbus::Error> error, sdbus::Variant value) {
        if (!alive.expired() && !error.has_value() && value.containsValueOfType<bool>()) {
          m_powerSaver = value.get<bool>();
          apply();
        }
      });
}

void Appearance::read(bool backend) {
  sdbus::IProxy* proxy = backend ? m_backend.get() : m_portal.get();
  proxy->callMethodAsync("Read")
      .onInterface(backend ? kBackendSettings : kPortalSettings)
      .withArguments(std::string(kAndromeda), std::string(kTheme))
      .uponReplyInvoke([this, alive = std::weak_ptr<bool>(m_alive), backend](
                           std::optional<sdbus::Error> error, sdbus::Variant raw) {
        if (alive.expired()) {
          return;
        }
        if (!error.has_value()) {
          takeTable(backend, unwrap(std::move(raw)));
        } else if (error->getName() == "org.freedesktop.portal.Error.NotFound") {
          // A shell without the table: follow the single keys.
          m_source = Keys{};
          readKeys(backend);
        } else if (!backend) {
          // No portal frontend (a bare session, the E2E bus): ask the shell's backend once.
          read(true);
        } else if (std::holds_alternative<Waiting>(m_source)) {
          // No shell yet: follow whatever it sends when it starts.
          m_source = Keys{};
        }
      });
}

void Appearance::readKeys(bool backend) {
  sdbus::IProxy* proxy = backend ? m_backend.get() : m_portal.get();
  const std::pair<const char*, const char*> keys[] = {
      {kNamespace, "color-scheme"}, {kNamespace, "accent-color"}, {kNamespace, "reduced-motion"}, {kNamespace, "contrast"},
      {kAndromeda, "ui-scale"},     {kAndromeda, "text-scale"},     {kAndromeda, "corner-radius-scale"}, {kAndromeda, "glass"},
      {kAndromeda, "frost"},        {kAndromeda, "liquid"},       {kAndromeda, "reduce-transparency"}, {kAndromeda, "compositor-blur"},
      {kAndromeda, "glass-style"},  {kAndromeda, "edge-reflection"}, {kAndromeda, "edge-reflection-strength"},
      {kAndromeda, "liquid-tint"},     {kAndromeda, "liquid-blur"},
      {kAndromeda, "glass-tint"},   {kAndromeda, "glass-blur"},      {kAndromeda, "glass-lens"},      {kAndromeda, "window-glass-tint"},
      {kAndromeda, "window-glass-blur"},
      {kAndromeda, "language"},     {kAndromeda, "pure-black"},   {kAndromeda, "animation-speed"},
      {kAndromeda, "note-reminders"},
      {kAndromeda, "window-button-style"},
  };
  for (const auto& [ns, key] : keys) {
    ++m_pendingKeys;
    proxy->callMethodAsync("Read")
        .onInterface(backend ? kBackendSettings : kPortalSettings)
        .withArguments(std::string(ns), std::string(key))
        .uponReplyInvoke([this, alive = std::weak_ptr<bool>(m_alive), ns = std::string(ns), key = std::string(key)](
                             std::optional<sdbus::Error> error, sdbus::Variant raw) {
          if (alive.expired()) {
            return;
          }
          --m_pendingKeys;
          if (!error.has_value() && std::holds_alternative<Keys>(m_source) && take(ns, key, unwrap(std::move(raw)))) {
            apply();
          }
        });
  }
}

void Appearance::readOwn(bool backend, const char* ns, const char* key) {
  sdbus::IProxy* proxy = backend ? m_backend.get() : m_portal.get();
  proxy->callMethodAsync("Read")
      .onInterface(backend ? kBackendSettings : kPortalSettings)
      .withArguments(std::string(ns), std::string(key))
      .uponReplyInvoke([this, alive = std::weak_ptr<bool>(m_alive), backend, ns, key](
                           std::optional<sdbus::Error> error, sdbus::Variant raw) {
        if (alive.expired()) {
          return;
        }
        if (!error.has_value()) {
          if (take(ns, key, unwrap(std::move(raw)))) {
            apply();
          }
        } else if (!backend) {
          // Ask our backend once if the frontend is absent or doesn't expose this key.
          readOwn(true, ns, key);
        }
      });
}

void Appearance::onSettingChanged(bool backend, const std::string& ns, const std::string& key, const sdbus::Variant& value) {
  // These two sit outside the theme table.
  if ((ns == kWmPreferences && key == kButtonLayout) || (ns == kInterfaceSettings && key == kClockFormat)) {
    if (take(ns, key, value)) {
      apply();
    }
    return;
  }
  if (ns == kAndromeda && key == kTheme) {
    takeTable(backend, value);
  } else if (std::holds_alternative<Keys>(m_source) && take(ns, key, value)) {
    apply();
  }
}

void Appearance::takeTable(bool backend, const sdbus::Variant& value) {
  using Map = std::map<std::string, sdbus::Variant>;
  if (!value.containsValueOfType<Map>()) {
    return;
  }
  const Map table = value.get<Map>();
  const auto instance = table.find("instance");
  const auto generation = table.find("generation");
  if (instance == table.end() || generation == table.end() || !instance->second.containsValueOfType<std::uint64_t>()
      || !generation->second.containsValueOfType<std::uint64_t>()) {
    return;
  }
  const Table next{
      .backend = backend,
      .instance = instance->second.get<std::uint64_t>(),
      .generation = generation->second.get<std::uint64_t>(),
  };
  if (const auto* last = std::get_if<Table>(&m_source);
      last != nullptr
      && (last->backend != backend || (last->instance == next.instance && last->generation >= next.generation))) {
    return;
  }
  for (const char* ns : {kNamespace, kAndromeda}) {
    const auto values = table.find(ns);
    if (values == table.end() || !values->second.containsValueOfType<Map>()) {
      continue;
    }
    const Map entries = values->second.get<Map>();
    // A shell that publishes only the old glass keys replaces the sliders an earlier one published.
    if (entries.contains("glass-style") && !entries.contains("glass-tint")) {
      m_glassKeys = {};
    }
    for (const auto& [key, v] : entries) {
      (void)take(ns, key, unwrap(v));
    }
  }
  m_source = next;
  apply();
}

bool Appearance::takeGlass(const std::string& key, const sdbus::Variant& value) {
  std::optional<float>* slider = key == "glass-tint"          ? &m_glassKeys.tint
                                 : key == "glass-blur"        ? &m_glassKeys.blur
                                 : key == "glass-lens"        ? &m_glassKeys.lens
                                 : key == "window-glass-tint" ? &m_glassKeys.windowTint
                                 : key == "window-glass-blur" ? &m_glassKeys.windowBlur
                                                              : nullptr;
  if (slider != nullptr) {
    if (!value.containsValueOfType<double>()) {
      return false;
    }
    *slider = static_cast<float>(std::clamp(value.get<double>(), 0.0, 1.0));
  } else if (key == "glass-style") {
    if (!value.containsValueOfType<std::uint32_t>()) {
      return false;
    }
    const auto last = static_cast<std::uint32_t>(glass::OldStyle::Tinted);
    if (!m_oldGlass) {
      m_oldGlass.emplace();
    }
    m_oldGlass->style = static_cast<glass::OldStyle>(std::min(value.get<std::uint32_t>(), last));
  } else if (key == "glass" || key == "frost" || key == "liquid" || key == "liquid-tint" || key == "liquid-blur") {
    if (!value.containsValueOfType<double>()) {
      return false;
    }
    if (!m_oldGlass) {
      m_oldGlass.emplace();
    }
    (key == "glass"         ? m_oldGlass->glass
     : key == "frost"       ? m_oldGlass->frost
     : key == "liquid"      ? m_oldGlass->liquid
     : key == "liquid-tint" ? m_oldGlass->liquidTint
                            : m_oldGlass->liquidBlur) = std::clamp(value.get<double>(), 0.0, 1.0);
  } else {
    return false;
  }
  const glass::Sliders old = m_oldGlass ? glass::convert(*m_oldGlass) : glass::Sliders{};
  m_glass.tint = m_glassKeys.tint.value_or(static_cast<float>(old.tint));
  m_glass.blur = m_glassKeys.blur.value_or(static_cast<float>(old.blur));
  m_glass.lens = m_glassKeys.lens.value_or(static_cast<float>(old.lens));
  m_glass.windowTint = m_glassKeys.windowTint.value_or(static_cast<float>(old.windowTint));
  m_glass.windowBlur = m_glassKeys.windowBlur.value_or(static_cast<float>(old.windowBlur));
  return true;
}

bool Appearance::take(const std::string& ns, const std::string& key, const sdbus::Variant& value) {
  if (ns == kWmPreferences && key == kButtonLayout) {
    if (!value.containsValueOfType<std::string>()) {
      return false;
    }
    m_buttonsLeft = Style::buttonLayoutLeft(value.get<std::string>());
    return true;
  }
  if (ns == kInterfaceSettings && key == kClockFormat) {
    if (!value.containsValueOfType<std::string>()) {
      return false;
    }
    const auto format = value.get<std::string>();
    if (format != "24h" && format != "12h") {
      return false;
    }
    m_hour24 = format == "24h";
    return true;
  }
  if (ns == kAndromeda && key == "edge-reflection-strength") {
    if (!value.containsValueOfType<double>()) {
      return false;
    }
    m_glass.edgeReflectionStrength = static_cast<float>(std::clamp(value.get<double>(), 0.0, 1.0));
    return true;
  }
  if (ns == kAndromeda && takeGlass(key, value)) {
    return true;
  }
  if (ns == kAndromeda
      && (key == "reduce-transparency" || key == "compositor-blur" || key == "edge-reflection" || key == "pure-black"
          || key == "note-reminders")) {
    if (!value.containsValueOfType<std::uint32_t>()) {
      return false;
    }
    const bool on = value.get<std::uint32_t>() == 1;
    if (key == "edge-reflection") {
      m_glass.edgeReflection = on;
    } else if (key == "reduce-transparency") {
      m_glass.reduceTransparency = on;
    } else if (key == "pure-black") {
      m_pureBlack = on;
    } else if (key == "note-reminders") {
      m_noteReminders = on;
    } else {
      m_compositorBlur = on;
    }
    return true;
  }
  if (ns == kAndromeda && key == "window-button-style") {
    if (!value.containsValueOfType<std::string>()) {
      return false;
    }
    m_buttonStyle = Style::parseWindowButtonStyle(value.get<std::string>());
    return true;
  }
  if (ns == kAndromeda && key == "language") {
    if (!value.containsValueOfType<std::string>()) {
      return false;
    }
    m_language = value.get<std::string>();
    return true;
  }
  if (ns == kAndromeda) {
    if (!value.containsValueOfType<double>()) {
      return false;
    }
    const double scale = value.get<double>();
    if (key == "corner-radius-scale") {
      m_cornerRadiusScale = std::clamp(scale, 0.0, 2.0);
      return true;
    }
    if (key == "animation-speed") {
      m_animationSpeed = std::max(scale, 0.0);
      return true;
    }
    if (scale < 0.5 || scale > 4.0) {
      return false;
    }
    if (key == "ui-scale") {
      if (m_portalUiScale) {
        m_uiScale = scale;
      }
    } else if (key == "text-scale") {
      m_textScale = scale;
    } else {
      return false;
    }
    return true;
  }
  if (ns != kNamespace) {
    return false;
  }
  if (key == "color-scheme" && value.containsValueOfType<std::uint32_t>()) {
    m_light = value.get<std::uint32_t>() == kPreferLight;
  } else if (key == "accent-color" && value.containsValueOfType<sdbus::Struct<double, double, double>>()) {
    const auto [r, g, b] = value.get<sdbus::Struct<double, double, double>>();
    m_hasAccent = r >= 0.0 && r <= 1.0 && g >= 0.0 && g <= 1.0 && b >= 0.0 && b <= 1.0;
    m_accent[0] = r;
    m_accent[1] = g;
    m_accent[2] = b;
  } else if (key == "reduced-motion" && value.containsValueOfType<std::uint32_t>()) {
    m_reducedMotion = value.get<std::uint32_t>() == 1;
  } else if (key == "contrast" && value.containsValueOfType<std::uint32_t>()) {
    m_highContrast = value.get<std::uint32_t>() == 1;
  } else {
    return false;
  }
  return true;
}

void Appearance::setUiScale(double scale) {
  m_portalUiScale = false;
  m_uiScale = scale;
  apply();
}

void Appearance::setScheme(ColorScheme scheme) {
  m_scheme = scheme;
  apply();
}

void Appearance::apply() {
  const auto paletteFor = [this](bool light) {
    Palette p = tokenPalette(light);
    if (m_hasAccent) {
      p.accent = rgba(static_cast<float>(m_accent[0]), static_cast<float>(m_accent[1]), static_cast<float>(m_accent[2]), 1.0F);
    }
    if (!light && m_pureBlack) {
      applyPureBlack(p);
    }
    if (m_highContrast) {
      applyHighContrast(p);
    }
    return p;
  };
  const bool light = m_scheme == ColorScheme::System ? m_light : m_scheme == ColorScheme::Light;
  setDarkPalette(paletteFor(false));
  setLightPalette(paletteFor(true));
  setResolvedThemeLight(light);
  setPalette(paletteFor(light));
  auto& motion = MotionService::instance();
  const bool animates = m_animationSpeed > 0.0;
  if (animates) {
    motion.setSpeed(static_cast<float>(m_animationSpeed));
  }
  motion.setEnabled(animates);
  motion.setReduced(m_reducedMotion);
  Style::setGlass(m_glass, m_compositorBlur);
  Style::setCornerRadiusScale(static_cast<float>(m_cornerRadiusScale));
  Style::setWindowButtonsLeft(m_buttonsLeft);
  Style::setWindowButtonStyle(m_buttonStyle);
  i18n::Service::instance().setLanguage(m_language);
  kLog.debug("scheme {}{}", light ? "light" : "dark", m_hasAccent ? " accent" : "");
  const Applied now{
      light,     m_hasAccent, m_reducedMotion, animates, m_highContrast, m_pureBlack, m_powerSaver, {m_accent[0], m_accent[1], m_accent[2]},
      m_uiScale, m_textScale, m_cornerRadiusScale, m_glass, m_compositorBlur, m_language, m_buttonsLeft, m_buttonStyle,
      m_hour24,
      m_noteReminders
  };
  if (now == m_applied) {
    return;
  }
  m_applied = now;
  if (m_changed) {
    m_changed();
  }
}
