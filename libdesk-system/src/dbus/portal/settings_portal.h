#pragma once

#include "protocols/glass_material.h"
#include "ui/style.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

class SessionBus;

namespace sdbus {
  class IObject;
  class Variant;
}

// Serves org.freedesktop.impl.portal.Settings under org.freedesktop.impl.portal.desktop.andromeda.shell, so apps follow
// the shell's appearance through xdg-desktop-portal. Setters stage values; publish() makes them visible: it emits
// SettingChanged for each changed key, then org.andromeda.appearance `theme` once, an a{sv} of {instance: t,
// generation: t, <namespace>: a{sv}}. The table holds each org.freedesktop.appearance, org.andromeda.appearance and
// org.andromeda.picture-text key the shell has set, so an app keeps its values for keys a restarted shell has not set yet. `instance` differs per
// shell process; `generation` grows by one per publish within it. Read and ReadAll serve the published values only.
class SettingsPortal {
public:
  explicit SettingsPortal(SessionBus& bus);
  ~SettingsPortal();

  SettingsPortal(const SettingsPortal&) = delete;
  SettingsPortal& operator=(const SettingsPortal&) = delete;

  // org.freedesktop.appearance color-scheme.
  void setDark(bool dark);
  // org.andromeda.appearance pure-black (1 = on): dark palettes put view on black (rulebook §4.3).
  void setPureBlack(bool pureBlack);
  // org.freedesktop.appearance accent-color (sRGB 0..1), contrast (high = 1), reduced-motion (reduce = 1).
  void setAccent(double r, double g, double b);
  void setHighContrast(bool high);
  void setReducedMotion(bool reduce);
  // org.andromeda.appearance animation-speed (a factor, 1 = default; 0: animations are off, every change is instant).
  void setAnimationSpeed(double speed);
  // org.andromeda.appearance ui-scale and text-scale (factors, 1 = default): apps scale their windows and text;
  // corner-radius-scale (0..2, 1 = default) scales their corner radii.
  void setScales(double uiScale, double textScale, double cornerRadiusScale);
  // org.andromeda.appearance note-reminders (1 = on): the Notes app says when a line will remind.
  void setNoteReminders(bool on);
  // org.andromeda.appearance language: the shell's language tag; empty means each app reads its locale environment.
  void setLanguage(const std::string& language);
  // org.andromeda.appearance glass-tint, glass-blur, glass-lens, window-glass-tint, window-glass-blur and
  // edge-reflection-strength (0..1), edge-reflection, reduce-transparency and compositor-blur (1 = on): apps take the same glass material as the shell.
  // Installed older apps read glass, frost, liquid, glass-style, liquid-tint and liquid-blur, set from the same sliders.
  void setGlass(const glass::Settings& settings, bool compositorBlur);
  // org.gnome.desktop.wm.preferences button-layout: GTK and Chromium title bars show minimize, maximize and close
  // on the same side as the compositor's title bars.
  void setButtonsLeft(bool left);
  // org.andromeda.appearance window-button-style: apps draw their own window buttons as the title bars do.
  void setButtonStyle(Style::WindowButtonStyle style);
  // org.gnome.desktop.interface clock-format, '24h' or '12h': apps and toolkits write times as the shell does.
  void setClock(bool hour24);
  // org.andromeda.picture-text keep-line-breaks and select-in-viewer (1 = on): how apps copy and select the text in
  // pictures.
  void setPictureText(bool keepLineBreaks, bool selectInViewer);
  // Publishes the staged values as one generation; nothing when no value changed.
  void publish();

  struct Values {
    // org.freedesktop.appearance color-scheme: 0 no preference, 1 prefer dark, 2 prefer light.
    std::uint32_t colorScheme = 0;
    // Out of range (-1) until the shell sets an accent: the spec's "no preference".
    std::array<double, 3> accent{-1.0, -1.0, -1.0};
    std::uint32_t contrast = 0;
    std::uint32_t reducedMotion = 0;
    double animationSpeed = 1.0;
    std::uint32_t pureBlack = 0;
    double uiScale = 1.0;
    double textScale = 1.0;
    double cornerRadiusScale = 1.0;
    std::string language;
    std::uint32_t noteReminders = 0;
    double glassTint = 0.0;
    double glassBlur = 0.5;
    double glassLens = 0.5;
    double windowGlassTint = 0.5;
    double windowGlassBlur = 0.4;
    std::uint32_t reduceTransparency = 0;
    std::uint32_t compositorBlur = 0;
    std::uint32_t edgeReflection = 1;
    double edgeReflectionStrength = 0.5;
    double glass = 0.5;
    double frost = 0.4;
    double liquid = 0.5;
    std::uint32_t glassStyle = 1;
    double liquidTint = 0.5;
    double liquidBlur = 0.1;
    std::string buttonLayout = ":minimize,maximize,close";
    std::string buttonStyle = "andromeda";
    std::string clockFormat = "24h";
    std::uint32_t keepLineBreaks = 1;
    std::uint32_t selectInViewer = 1;
    bool operator==(const Values&) const = default;
  };

private:
  SessionBus& m_bus;
  std::unique_ptr<sdbus::IObject> m_object;
  Values m_staged;
  Values m_published;
  // One bit per key (kSettings order in the .cpp): the shell has set it.
  std::uint32_t m_stagedKeys = 0;
  std::uint32_t m_publishedKeys = 0;
  // The wall clock in ns at construction.
  std::uint64_t m_instance = 0;
  std::uint64_t m_generation = 0;

  void stage(std::string_view key);
  void emitChanged(const char* ns, const char* key, const sdbus::Variant& value);
  [[nodiscard]] sdbus::Variant themeVariant() const;
};
