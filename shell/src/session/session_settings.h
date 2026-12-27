#pragma once

#include "config/enum_option.h"
#include "config/override_value.h"
#include "core/input/key_chord.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct Config;

enum class SessionActionButtonVariant : std::uint8_t {
  Default,
  Primary,
  Secondary,
  Destructive,
  Outline,
  Ghost,
};

constexpr EnumOption<SessionActionButtonVariant> kSessionActionButtonVariants[] = {
    {SessionActionButtonVariant::Default, "default", "settings.session-actions.variant.default"},
    {SessionActionButtonVariant::Primary, "primary", "settings.session-actions.variant.primary"},
    {SessionActionButtonVariant::Secondary, "secondary", "settings.session-actions.variant.secondary"},
    {SessionActionButtonVariant::Destructive, "destructive", "settings.session-actions.variant.destructive"},
    {SessionActionButtonVariant::Outline, "outline", "settings.session-actions.variant.outline"},
    {SessionActionButtonVariant::Ghost, "ghost", "settings.session-actions.variant.ghost"},
};

struct SessionAction {
  // "lock" | "lock_down" | "logout" | "suspend" | "lock_and_suspend" | "reboot" | "reboot_uefi" | "shutdown" |
  // "hibernate" | "suspend_then_hibernate" | "command"
  std::string action;
  bool enabled = true;
  // When set, runs via `process::runAsync` (shell string) instead of the built-in handler.
  std::optional<std::string> command = std::nullopt;
  std::optional<std::string> label = std::nullopt;
  std::optional<std::string> glyph = std::nullopt;
  SessionActionButtonVariant variant = SessionActionButtonVariant::Default;
  std::optional<KeyChord> shortcut = std::nullopt;
  // Lock-screen trigger. Never a text-producing key: the password field owns those.
  std::optional<KeyChord> lockscreenShortcut = std::nullopt;

  bool operator==(const SessionAction&) const = default;
};

[[nodiscard]] OverrideRows overrideRows(const std::vector<SessionAction>& actions);
[[nodiscard]] std::vector<SessionAction> defaultSessionActions();

// [shell.session]
struct SessionSettings {
  std::vector<SessionAction> actions = defaultSessionActions();
  // Optional overrides for built-in session power commands. Empty = auto-detect at runtime.
  struct PowerConfig {
    // Shell strings run with `/bin/sh -lc` (shell=True).
    // When unset, Andromeda tries a prioritized backend list (systemd/logind/privileged helpers).
    std::optional<std::string> suspend;
    std::optional<std::string> reboot;
    std::optional<std::string> shutdown;
    std::optional<std::string> hibernate;
    std::optional<std::string> suspendThenHibernate;

    bool operator==(const PowerConfig&) const = default;
  } power;

  bool operator==(const SessionSettings&) const = default;
};

// The session settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const SessionSettings& sessionSettings(const Config& config);
