#pragma once

#include "app/color_scheme.h"
#include "dbus/name_owner_watch.h"
#include "protocols/glass_material.h"
#include "ui/style.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>

class SessionBus;
namespace sdbus {
  class IProxy;
  class Variant;
}

// Follows the desktop's appearance for an app process from the Settings portal (the public frontend, else the Andromeda
// shell backend directly): the shell's org.andromeda.appearance `theme` table, one apply per generation, or, from a
// shell without it, the single org.freedesktop.appearance and org.andromeda.appearance keys. Battery saver comes from
// the PowerProfileMonitor portal. Applies them to the andromeda-ui palette, Style and MotionService. `changed` runs after
// each change so windows rebuild.
class Appearance {
public:
  // uiScale: the window system's, when it names one; then the portal's ui-scale does not count.
  Appearance(SessionBus& bus, std::function<void()> changed, std::optional<double> uiScale = std::nullopt);
  ~Appearance();
  void setUiScale(double scale); // from the window system, as above
  // Reduced motion, animations off or battery saver: decorative motion (theme scenes) stays still.
  [[nodiscard]] bool holdMotion() const noexcept { return m_reducedMotion || m_animationSpeed == 0.0 || m_powerSaver; }
  // The window system's scale, else org.andromeda.appearance ui-scale, and its text-scale; 1 until they are published.
  [[nodiscard]] float uiScale() const noexcept { return static_cast<float>(m_uiScale); }
  [[nodiscard]] float textScale() const noexcept { return static_cast<float>(m_textScale); }
  // org.gnome.desktop.interface clock-format; 24 hours until the desktop publishes it.
  [[nodiscard]] bool hour24() const noexcept { return m_hour24; }
  // org.andromeda.appearance note-reminders: the shell reminds of note lines; off until it says so.
  [[nodiscard]] bool noteReminders() const noexcept { return m_noteReminders; }
  // Light or Dark wins over the desktop's color-scheme until System.
  void setScheme(ColorScheme scheme);
  // False while the first read is out: the scales are still the defaults.
  [[nodiscard]] bool ready() const noexcept { return !std::holds_alternative<Waiting>(m_source) && m_pendingKeys == 0; }
  Appearance(const Appearance&) = delete;
  Appearance& operator=(const Appearance&) = delete;

private:
  // Everything that was read, again: an owner that restarted tells only later changes.
  void refresh();
  void readPowerSaver();
  void read(bool backend);
  void readKeys(bool backend);
  // A key outside the theme table (button-layout, clock-format): read and followed on its own.
  void readOwn(bool backend, const char* ns, const char* key);
  void onSettingChanged(bool backend, const std::string& ns, const std::string& key, const sdbus::Variant& value);
  // Takes a `theme` table and applies it, unless another proxy delivered it or it is not newer than the applied one.
  void takeTable(bool backend, const sdbus::Variant& value);
  // Stores one setting; false for a namespace, key or type this class does not follow.
  bool take(const std::string& ns, const std::string& key, const sdbus::Variant& value);
  bool takeGlass(const std::string& key, const sdbus::Variant& value);
  void apply();

  struct Waiting {};
  struct Keys {};
  struct Table {
    bool backend = false;
    std::uint64_t instance = 0;
    std::uint64_t generation = 0;
  };
  std::variant<Waiting, Keys, Table> m_source;
  int m_pendingKeys = 0; // single-key reads without a reply

  SessionBus& m_bus;
  std::function<void()> m_changed;
  std::unique_ptr<sdbus::IProxy> m_portal;
  std::unique_ptr<sdbus::IProxy> m_backend;
  std::unique_ptr<sdbus::IProxy> m_power;
  NameOwnerWatch m_portalOwner;
  NameOwnerWatch m_backendOwner;
  bool m_light = false; // the desktop color-scheme
  ColorScheme m_scheme = ColorScheme::System;
  bool m_hasAccent = false;
  bool m_reducedMotion = false;
  double m_animationSpeed = 1.0; // 0: animations are off
  bool m_highContrast = false;
  bool m_pureBlack = false;
  bool m_powerSaver = false;
  double m_accent[3] = {0.0, 0.0, 0.0};
  double m_uiScale = 1.0;
  bool m_portalUiScale = true; // false once the window system named one
  double m_textScale = 1.0;
  double m_cornerRadiusScale = 1.0;
  std::string m_language; // empty: the locale environment
  bool m_buttonsLeft = false; // window buttons lead the header (button-layout puts close left of the ':')
  Style::WindowButtonStyle m_buttonStyle = Style::WindowButtonStyle::Andromeda;
  bool m_hour24 = true;
  bool m_noteReminders = false;
  // Style::setGlass inputs; the defaults match Style's.
  glass::Settings m_glass;
  // The glass sliders the shell published; one it has not takes the converted old keys.
  struct GlassKeys {
    std::optional<float> tint;
    std::optional<float> blur;
    std::optional<float> lens;
    std::optional<float> windowTint;
    std::optional<float> windowBlur;
  };
  GlassKeys m_glassKeys;
  std::optional<glass::OldSettings> m_oldGlass;
  bool m_compositorBlur = false;
  struct Applied {
    bool light = false;
    bool hasAccent = false;
    bool reducedMotion = false;
    bool animates = true;
    bool highContrast = false;
    bool pureBlack = false;
    bool powerSaver = false;
    std::array<double, 3> accent{};
    double uiScale = 1.0;
    double textScale = 1.0;
    double cornerRadiusScale = 1.0;
    glass::Settings glass;
    bool compositorBlur = false;
    std::string language;
    bool buttonsLeft = false;
    Style::WindowButtonStyle buttonStyle = Style::WindowButtonStyle::Andromeda;
    bool hour24 = true;
    bool noteReminders = false;
    bool operator==(const Applied&) const = default;
  };
  Applied m_applied; // what windows last built with; the defaults match the startup palette
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
