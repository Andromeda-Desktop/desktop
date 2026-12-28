#include "config/config_watcher.h"
#include "core/log.h"
#include "desktop-unstable-v1-protocol.h"
#include "input/assist_keyboard.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/hover_clicker.h"
#include "input/input_capture.h"
#include "input/input_settings.h"
#include "input/keyboard.h"
#include "input/keyboard_leds.h"
#include "input/large_text_reader.h"
#include "input/seat.h"
#include "input/system_keymap.h"
#include "input/text_input.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "lock/session_lock.h"
#include "output/display_store.h"
#include "output/identity.h"
#include "output/auto_rotate.h"
#include "output/lid_hold.h"
#include "output/mirror.h"
#include "output/output.h"
#include "overview/overview.h"
#include "qos/controller.h"
#include "qos/holds.h"
#include "scene/effect_registry.h"
#include "scene/hint_rect.h"
#include "scene/quit_confirm.h"
#include "server/allocator.h"
#include "server/backend_manager.h"
#include "server/session_settings.h"
#include "server/desktop_output_manager.h"
#include "server/desktop_settings_manager.h"
#include "server/desktop_shell.h"
#include "server/focus.h"
#include "server/global_shortcut_service.h"
#include "server/ipc.h"
#include "server/server.h"
#include "server/server_events_internal.h"
#include "util/surface_client.h"
#include "view/popup.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <linux/input.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {
    constexpr Logger kLog("server");
    // How long a resumed session waits for libinput to add its lid switch again.
    constexpr int kLidResumeGraceMs = 2000;
    using server_events::applyPointerConfig;

    const char* deviceName(const wlr_input_device* device) {
      return device->name != nullptr ? device->name : "unknown";
    }

    void applyNaturalScroll(
        libinput_device* libinputDevice, const wlr_input_device* device, const std::optional<bool>& configured,
        std::string_view setting
    ) {
      if (libinput_device_config_scroll_has_natural_scroll(libinputDevice) == 0) {
        if (configured) {
          kLog.warn("input: '{}' does not support {}", deviceName(device), setting);
        }
        return;
      }
      const bool enabled =
          configured.value_or(libinput_device_config_scroll_get_default_natural_scroll_enabled(libinputDevice) != 0);
      if (libinput_device_config_scroll_set_natural_scroll_enabled(libinputDevice, enabled)
          != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        kLog.warn("input: failed to apply {} to '{}'", setting, deviceName(device));
      }
    }

    void applyLeftHanded(
        libinput_device* libinputDevice, const wlr_input_device* device, const std::optional<bool>& configured,
        std::string_view setting
    ) {
      if (libinput_device_config_left_handed_is_available(libinputDevice) == 0) {
        if (configured) {
          kLog.warn("input: '{}' does not support {}", deviceName(device), setting);
        }
        return;
      }
      const bool enabled = configured.value_or(libinput_device_config_left_handed_get_default(libinputDevice) != 0);
      if (libinput_device_config_left_handed_set(libinputDevice, enabled) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        if (configured) {
          kLog.warn("input: failed to apply {} to '{}'", setting, deviceName(device));
        } else {
          kLog.warn("input: failed to restore the default left-handed state for '{}'", deviceName(device));
        }
      }
    }

    void applyScrollMethod(
        libinput_device* libinputDevice, const wlr_input_device* device, std::optional<ScrollMethod> configured,
        std::string_view setting
    ) {
      const uint32_t methods = libinput_device_config_scroll_get_methods(libinputDevice);
      if (methods == 0) {
        if (configured) {
          kLog.warn("input: '{}' does not support {}", deviceName(device), setting);
        }
        return;
      }
      // applyScrollButton() runs first and owns on-button-down scrolling; restoring the default here would undo it.
      if (!configured
          && libinput_device_config_scroll_get_method(libinputDevice) == LIBINPUT_CONFIG_SCROLL_ON_BUTTON_DOWN) {
        return;
      }
      enum libinput_config_scroll_method method = libinput_device_config_scroll_get_default_method(libinputDevice);
      if (configured) {
        enum libinput_config_scroll_method requested = LIBINPUT_CONFIG_SCROLL_2FG;
        const char* requestedName = "two_finger";
        switch (*configured) {
        case ScrollMethod::TwoFinger:
          break;
        case ScrollMethod::Edge:
          requested = LIBINPUT_CONFIG_SCROLL_EDGE;
          requestedName = "edge";
          break;
        case ScrollMethod::None:
          requested = LIBINPUT_CONFIG_SCROLL_NO_SCROLL;
          requestedName = "none";
          break;
        }
        if (requested != LIBINPUT_CONFIG_SCROLL_NO_SCROLL && (methods & requested) == 0) {
          kLog.warn("input: '{}' does not support the {} scroll method", deviceName(device), requestedName);
          return;
        }
        method = requested;
      }
      if (libinput_device_config_scroll_set_method(libinputDevice, method) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        if (configured) {
          kLog.warn("input: failed to apply {} to '{}'", setting, deviceName(device));
        } else {
          kLog.warn("input: failed to restore the default scroll method for '{}'", deviceName(device));
        }
      }
    }

    void applyClickMethod(
        libinput_device* libinputDevice, const wlr_input_device* device, std::optional<ClickMethod> configured,
        std::string_view setting
    ) {
      const uint32_t methods = libinput_device_config_click_get_methods(libinputDevice);
      if (methods == 0) {
        if (configured) {
          kLog.warn("input: '{}' does not support {}", deviceName(device), setting);
        }
        return;
      }
      enum libinput_config_click_method method = libinput_device_config_click_get_default_method(libinputDevice);
      if (configured) {
        enum libinput_config_click_method requested = LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS;
        const char* requestedName = "button_areas";
        switch (*configured) {
        case ClickMethod::ButtonAreas:
          break;
        case ClickMethod::ClickFinger:
          requested = LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER;
          requestedName = "clickfinger";
          break;
        }
        if ((methods & requested) == 0) {
          kLog.warn("input: '{}' does not support the {} click method", deviceName(device), requestedName);
          return;
        }
        method = requested;
      }
      if (libinput_device_config_click_set_method(libinputDevice, method) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        if (configured) {
          kLog.warn("input: failed to apply {} to '{}'", setting, deviceName(device));
        } else {
          kLog.warn("input: failed to restore the default click method for '{}'", deviceName(device));
        }
      }
    }

    void applyTapButtonMap(
        libinput_device* libinputDevice, const wlr_input_device* device, std::optional<TapButtonMap> configured,
        std::string_view setting
    ) {
      if (!configured) {
        if (libinput_device_config_tap_set_button_map(
                libinputDevice, libinput_device_config_tap_get_default_button_map(libinputDevice)
            )
            != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          kLog.warn("input: failed to restore the default tap button map for '{}'", deviceName(device));
        }
        return;
      }
      enum libinput_config_tap_button_map requested = LIBINPUT_CONFIG_TAP_MAP_LRM;
      switch (*configured) {
      case TapButtonMap::LeftRightMiddle:
        break;
      case TapButtonMap::LeftMiddleRight:
        requested = LIBINPUT_CONFIG_TAP_MAP_LMR;
        break;
      }
      if (libinput_device_config_tap_set_button_map(libinputDevice, requested) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        kLog.warn("input: failed to apply {} to '{}'", setting, deviceName(device));
      }
    }

    // libinput's on-button-down scrolling: while the configured button is held (or latched, with the lock), motion
    // turns into scroll events and the button itself stops clicking.
    void applyScrollButton(
        libinput_device* libinputDevice, const wlr_input_device* device, std::optional<uint32_t> configuredButton,
        std::optional<bool> configuredLock, std::string_view buttonSetting, std::string_view lockSetting
    ) {
      const bool supported =
          (libinput_device_config_scroll_get_methods(libinputDevice) & LIBINPUT_CONFIG_SCROLL_ON_BUTTON_DOWN) != 0;
      if (!supported) {
        if (configuredButton) {
          kLog.warn("input: '{}' does not support {}", deviceName(device), buttonSetting);
        } else if (configuredLock) {
          kLog.warn("input: '{}' does not support {}", deviceName(device), lockSetting);
        }
        return;
      }

      if (!configuredButton) {
        if (configuredLock) {
          kLog.warn("input: '{}' ignores {} because {} is not set", deviceName(device), lockSetting, buttonSetting);
        }
        // The device may still carry a button-down method from an earlier config, so every default has to go back.
        if (libinput_device_config_scroll_set_method(
                libinputDevice, libinput_device_config_scroll_get_default_method(libinputDevice)
            ) != LIBINPUT_CONFIG_STATUS_SUCCESS
            || libinput_device_config_scroll_set_button(
                   libinputDevice, libinput_device_config_scroll_get_default_button(libinputDevice)
               ) != LIBINPUT_CONFIG_STATUS_SUCCESS
            || libinput_device_config_scroll_set_button_lock(
                   libinputDevice, libinput_device_config_scroll_get_default_button_lock(libinputDevice)
               ) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          kLog.warn("input: failed to restore the default scroll button state for '{}'", deviceName(device));
        }
        return;
      }

      if (libinput_device_config_scroll_set_button(libinputDevice, *configuredButton)
          != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        const char* name = mouseButtonName(*configuredButton);
        kLog.warn(
            "input: could not apply {} to '{}': the device has no {} button", buttonSetting, deviceName(device),
            name != nullptr ? name : "such"
        );
        return;
      }
      if (libinput_device_config_scroll_set_method(libinputDevice, LIBINPUT_CONFIG_SCROLL_ON_BUTTON_DOWN)
          != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        kLog.warn("input: failed to apply {} to '{}'", buttonSetting, deviceName(device));
        return;
      }
      const auto lockState = configuredLock.value_or(
                                 libinput_device_config_scroll_get_default_button_lock(libinputDevice)
                                 == LIBINPUT_CONFIG_SCROLL_BUTTON_LOCK_ENABLED
                             )
          ? LIBINPUT_CONFIG_SCROLL_BUTTON_LOCK_ENABLED
          : LIBINPUT_CONFIG_SCROLL_BUTTON_LOCK_DISABLED;
      if (libinput_device_config_scroll_set_button_lock(libinputDevice, lockState) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        kLog.warn("input: failed to apply {} to '{}'", lockSetting, deviceName(device));
      }
    }

    void applyMouseAcceleration(
        libinput_device* libinputDevice, const wlr_input_device* device,
        const std::optional<AccelProfile>& configuredProfile, const std::optional<double>& configuredSensitivity,
        std::string_view accelSetting, std::string_view sensitivitySetting
    ) {
      if (libinput_device_config_accel_is_available(libinputDevice) == 0) {
        return;
      }

      if (!configuredProfile) {
        const auto profile = libinput_device_config_accel_get_default_profile(libinputDevice);
        if (libinput_device_config_accel_set_profile(libinputDevice, profile) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          kLog.warn("input: failed to restore the default acceleration profile for '{}'", deviceName(device));
          return;
        }
      } else {
        enum libinput_config_accel_profile profile = LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT;
        const char* profileName = "flat";
        switch (configuredProfile->kind) {
        case AccelProfile::Kind::Flat:
          break;
        case AccelProfile::Kind::Adaptive:
          profile = LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE;
          profileName = "adaptive";
          break;
        case AccelProfile::Kind::Custom:
          profile = LIBINPUT_CONFIG_ACCEL_PROFILE_CUSTOM;
          profileName = "custom";
          break;
        }
        if ((libinput_device_config_accel_get_profiles(libinputDevice) & profile) == 0) {
          kLog.warn("input: '{}' does not support the {} acceleration profile", deviceName(device), profileName);
          return;
        }

        if (configuredProfile->kind == AccelProfile::Kind::Custom) {
          libinput_config_accel* acceleration = libinput_config_accel_create(profile);
          if (acceleration == nullptr) {
            kLog.warn("input: failed to create custom acceleration profile for '{}'", deviceName(device));
            return;
          }
          const auto pointsStatus = libinput_config_accel_set_points(
              acceleration, LIBINPUT_ACCEL_TYPE_MOTION, configuredProfile->step, configuredProfile->points.size(),
              configuredProfile->points.data()
          );
          const auto applyStatus = pointsStatus == LIBINPUT_CONFIG_STATUS_SUCCESS
              ? libinput_device_config_accel_apply(libinputDevice, acceleration)
              : pointsStatus;
          libinput_config_accel_destroy(acceleration);
          if (applyStatus != LIBINPUT_CONFIG_STATUS_SUCCESS) {
            kLog.warn("input: failed to apply {} to '{}'", accelSetting, deviceName(device));
          }
          return;
        }

        if (libinput_device_config_accel_set_profile(libinputDevice, profile) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          kLog.warn("input: failed to apply {} to '{}'", accelSetting, deviceName(device));
          return;
        }
      }

      const double sensitivity =
          configuredSensitivity.value_or(libinput_device_config_accel_get_default_speed(libinputDevice));
      if (libinput_device_config_accel_set_speed(libinputDevice, sensitivity) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        if (configuredSensitivity) {
          kLog.warn("input: failed to apply {} to '{}'", sensitivitySetting, deviceName(device));
        } else {
          kLog.warn("input: failed to restore the default acceleration speed for '{}'", deviceName(device));
        }
      }
    }

    // A touchscreen is a physical panel, so with no map_to_output it follows the output the device reports, or else
    // the only enabled built-in panel. Two built-in panels are ambiguous and leave the device on the full layout.
    Output* defaultTouchOutput(std::span<const std::unique_ptr<Output>> outputs, const char* reported) {
      Output* builtin = nullptr;
      bool ambiguous = false;
      for (const auto& output : outputs) {
        if (!output->wlr()->enabled) {
          continue;
        }
        const std::string_view name = output->wlr()->name;
        if (reported != nullptr && name == reported) {
          return output.get();
        }
        if (builtInPanelName(name)) {
          ambiguous = builtin != nullptr;
          builtin = output.get();
        }
      }
      return ambiguous ? nullptr : builtin;
    }

    // libinput gives a calibration matrix only to a tablet one draws on directly; a display tablet plugged in over USB
    // is another screen.
    bool penOnPanel(wlr_input_device& device) {
      if (wlr_input_device_is_libinput(&device) == 0) {
        return false;
      }
      libinput_device* handle = wlr_libinput_get_device_handle(&device);
      return handle != nullptr
          && libinput_device_config_calibration_has_matrix(handle) != 0
          && libinput_device_get_id_bustype(handle) != BUS_USB;
    }
  } // namespace

  namespace server_events {
    void applyPointerConfig(wlr_input_device* device) {
      if (!wlr_input_device_is_libinput(device)) {
        return;
      }
      libinput_device* libinputDevice = wlr_libinput_get_device_handle(device);
      if (libinputDevice == nullptr) {
        return;
      }

      const InputSettings& input = inputSettings();
      const InputSettings::Device* override = input.findDevice(device->name != nullptr ? device->name : "");

      const bool isTouchpad = libinput_device_config_tap_get_finger_count(libinputDevice) > 0;
      const bool enabled =
          override != nullptr && override->enabled ? *override->enabled : !isTouchpad || input.touchpad.enabled;
      if ((libinput_device_config_send_events_get_modes(libinputDevice) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) != 0) {
        libinput_device_config_send_events_set_mode(
            libinputDevice, enabled ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
        );
      } else if (!enabled) {
        kLog.warn("input: '{}' cannot be disabled", deviceName(device));
      }
      if (!enabled) {
        return;
      }

      if (isTouchpad) {
        const std::optional<bool>& tap = override != nullptr && override->tap ? override->tap : input.touchpad.tap;
        const auto tapState =
            tap.value_or(libinput_device_config_tap_get_default_enabled(libinputDevice) == LIBINPUT_CONFIG_TAP_ENABLED)
            ? LIBINPUT_CONFIG_TAP_ENABLED
            : LIBINPUT_CONFIG_TAP_DISABLED;
        if (libinput_device_config_tap_set_enabled(libinputDevice, tapState) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          kLog.warn(
              "input: failed to apply {} to '{}'",
              override != nullptr && override->tap ? "input.device.tap" : "input.touchpad.tap", deviceName(device)
          );
        }
        const bool hasTapDragOverride = override != nullptr && override->tapAndDrag.has_value();
        const std::optional<bool>& tapAndDrag = hasTapDragOverride ? override->tapAndDrag : input.touchpad.tapAndDrag;
        const auto tapDragState =
            tapAndDrag.value_or(
                libinput_device_config_tap_get_default_drag_enabled(libinputDevice) == LIBINPUT_CONFIG_DRAG_ENABLED
            )
            ? LIBINPUT_CONFIG_DRAG_ENABLED
            : LIBINPUT_CONFIG_DRAG_DISABLED;
        if (libinput_device_config_tap_set_drag_enabled(libinputDevice, tapDragState)
            != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          kLog.warn(
              "input: failed to apply {} to '{}'",
              hasTapDragOverride ? "input.device.tap_and_drag" : "input.touchpad.tap_and_drag", deviceName(device)
          );
        }
        const bool hasDragLockOverride = override != nullptr && override->dragLock.has_value();
        const std::optional<DragLock>& dragLock = hasDragLockOverride ? override->dragLock : input.touchpad.dragLock;
        enum libinput_config_drag_lock_state dragLockState =
            libinput_device_config_tap_get_default_drag_lock_enabled(libinputDevice);
        if (dragLock) {
          switch (*dragLock) {
          case DragLock::Off:
            dragLockState = LIBINPUT_CONFIG_DRAG_LOCK_DISABLED;
            break;
          case DragLock::Timeout:
            dragLockState = LIBINPUT_CONFIG_DRAG_LOCK_ENABLED_TIMEOUT;
            break;
          case DragLock::Sticky:
            dragLockState = LIBINPUT_CONFIG_DRAG_LOCK_ENABLED_STICKY;
            break;
          }
        }
        if (libinput_device_config_tap_set_drag_lock_enabled(libinputDevice, dragLockState)
            != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          kLog.warn(
              "input: failed to apply {} to '{}'",
              hasDragLockOverride ? "input.device.drag_lock" : "input.touchpad.drag_lock", deviceName(device)
          );
        }
        if ((libinput_device_config_send_events_get_modes(libinputDevice)
             & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED_ON_EXTERNAL_MOUSE)
            != 0) {
          const auto sendEventsMode = input.touchpad.disableOnExternalMouse.value_or(
                                          libinput_device_config_send_events_get_default_mode(libinputDevice)
                                          == LIBINPUT_CONFIG_SEND_EVENTS_DISABLED_ON_EXTERNAL_MOUSE
                                      )
              ? LIBINPUT_CONFIG_SEND_EVENTS_DISABLED_ON_EXTERNAL_MOUSE
              : LIBINPUT_CONFIG_SEND_EVENTS_ENABLED;
          if (libinput_device_config_send_events_set_mode(libinputDevice, sendEventsMode)
              != LIBINPUT_CONFIG_STATUS_SUCCESS) {
            kLog.warn("input: failed to apply input.touchpad.disable_on_external_mouse to '{}'", deviceName(device));
          }
        } else if (input.touchpad.disableOnExternalMouse) {
          kLog.warn(
              "input: could not apply input.touchpad.disable_on_external_mouse to '{}': device does not support "
              "disabling on external mouse",
              deviceName(device)
          );
        }
        const bool hasDwtOverride = override != nullptr && override->disableWhileTyping.has_value();
        const std::optional<bool>& dwt =
            hasDwtOverride ? override->disableWhileTyping : input.touchpad.disableWhileTyping;
        const std::string_view dwtSetting =
            hasDwtOverride ? "input.device.disable_while_typing" : "input.touchpad.disable_while_typing";
        if (libinput_device_config_dwt_is_available(libinputDevice)) {
          const auto dwtState =
              dwt.value_or(
                  libinput_device_config_dwt_get_default_enabled(libinputDevice) == LIBINPUT_CONFIG_DWT_ENABLED
              )
              ? LIBINPUT_CONFIG_DWT_ENABLED
              : LIBINPUT_CONFIG_DWT_DISABLED;
          if (libinput_device_config_dwt_set_enabled(libinputDevice, dwtState) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
            if (dwt) {
              kLog.warn("input: failed to apply {} to '{}'", dwtSetting, deviceName(device));
            } else {
              kLog.warn("input: failed to restore default disable-while-typing for '{}'", deviceName(device));
            }
          }
        } else if (dwt) {
          kLog.warn(
              "input: could not apply {} to '{}': device does not support disable-while-typing", dwtSetting,
              deviceName(device)
          );
        }
        const bool hasTapMapOverride = override != nullptr && override->tapButtonMap.has_value();
        const std::optional<TapButtonMap>& tapButtonMap =
            hasTapMapOverride ? override->tapButtonMap : input.touchpad.tapButtonMap;
        applyTapButtonMap(
            libinputDevice, device, tapButtonMap,
            hasTapMapOverride ? "input.device.tap_button_map" : "input.touchpad.tap_button_map"
        );
      }

      const bool hasClickOverride = override != nullptr && override->clickMethod.has_value();
      const std::optional<ClickMethod> clickMethod = hasClickOverride ? override->clickMethod
          : isTouchpad                                                ? input.touchpad.clickMethod
                                                                      : std::nullopt;
      applyClickMethod(
          libinputDevice, device, clickMethod,
          hasClickOverride ? "input.device.click_method" : "input.touchpad.click_method"
      );

      const std::optional<bool>& naturalScroll = override != nullptr && override->naturalScroll
          ? override->naturalScroll
          : isTouchpad ? input.touchpad.naturalScroll
                       : input.mouse.naturalScroll;
      applyNaturalScroll(
          libinputDevice, device, naturalScroll,
          override != nullptr && override->naturalScroll ? "input.device.natural_scroll"
              : isTouchpad                               ? "input.touchpad.natural_scroll"
                                                         : "input.mouse.natural_scroll"
      );

      const std::optional<bool>& leftHanded = override != nullptr && override->leftHanded ? override->leftHanded
          : isTouchpad                                                                    ? input.touchpad.leftHanded
                                                                                          : input.mouse.leftHanded;
      applyLeftHanded(
          libinputDevice, device, leftHanded,
          override != nullptr && override->leftHanded ? "input.device.left_handed"
              : isTouchpad                            ? "input.touchpad.left_handed"
                                                      : "input.mouse.left_handed"
      );

      // Button scrolling has no `[input.touchpad]` counterpart: a touchpad only gets it from its own device rule,
      // never from `[input.mouse]`, since claiming a button there would cost the pad its two-finger scrolling.
      const std::optional<uint32_t> scrollButton = override != nullptr && override->scrollButton
          ? override->scrollButton
          : isTouchpad ? std::nullopt
                       : input.mouse.scrollButton;
      const std::optional<bool> scrollButtonLock = override != nullptr && override->scrollButtonLock
          ? override->scrollButtonLock
          : isTouchpad ? std::nullopt
                       : input.mouse.scrollButtonLock;
      applyScrollButton(
          libinputDevice, device, scrollButton, scrollButtonLock,
          override != nullptr && override->scrollButton ? "input.device.scroll_button" : "input.mouse.scroll_button",
          override != nullptr && override->scrollButtonLock ? "input.device.scroll_button_lock"
                                                            : "input.mouse.scroll_button_lock"
      );

      const bool hasMethodOverride = override != nullptr && override->scrollMethod.has_value();
      const bool ruleOwnsScrollButton = override != nullptr && override->scrollButton.has_value();
      const std::optional<ScrollMethod> scrollMethod = hasMethodOverride ? override->scrollMethod
          : ruleOwnsScrollButton                                         ? std::nullopt
          : isTouchpad                                                   ? input.touchpad.scrollMethod
                                                                         : std::nullopt;
      applyScrollMethod(
          libinputDevice, device, scrollMethod,
          hasMethodOverride ? "input.device.scroll_method" : "input.touchpad.scroll_method"
      );

      const std::optional<AccelProfile> accelProfile = override != nullptr && override->accelProfile
          ? override->accelProfile
          : isTouchpad ? input.touchpad.accelProfile
                       : std::optional{input.mouse.accelProfile};
      const std::optional<double> sensitivity = override != nullptr && override->sensitivity ? override->sensitivity
          : isTouchpad ? input.touchpad.sensitivity
                       : std::optional{input.mouse.sensitivity};
      applyMouseAcceleration(
          libinputDevice, device, accelProfile, sensitivity,
          override != nullptr && override->accelProfile ? "input.device.accel_profile"
              : isTouchpad                              ? "input.touchpad.accel_profile"
                                                        : "input.mouse.accel_profile",
          override != nullptr && override->sensitivity ? "input.device.sensitivity"
              : isTouchpad                             ? "input.touchpad.sensitivity"
                                                       : "input.mouse.sensitivity"
      );
    }
  } // namespace server_events

  std::vector<InputDeviceInfo> Server::inputDevices() const {
    std::vector<InputDeviceInfo> devices;
    const auto add = [&](wlr_input_device* device, uint32_t kind) {
      bool physical = device != nullptr && wlr_input_device_is_libinput(device);
#ifdef ANDROMEDA_TEST_IPC
      physical = physical
          || (m_touchForTest != nullptr && device == &m_touchForTest->base)
          || (m_mouseForTest != nullptr && device == &m_mouseForTest->base)
          || (m_touchpadForTest != nullptr && device == &m_touchpadForTest->base);
#endif
      if (physical && device->name != nullptr) {
        devices.push_back({.name = device->name, .kind = kind});
      }
    };
    for (const auto& keyboard : m_keyboards) {
      add(&keyboard->wlr()->base, DSK_SETTINGS_MANAGER_V1_KIND_KEYBOARD);
    }
    for (const auto& pointer : m_pointers) {
      if (touchscreensOwn(pointer->device)) {
        continue;
      }
      libinput_device* handle =
          wlr_input_device_is_libinput(pointer->device) ? wlr_libinput_get_device_handle(pointer->device) : nullptr;
      bool touchpad = handle != nullptr && libinput_device_config_tap_get_finger_count(handle) > 0;
#ifdef ANDROMEDA_TEST_IPC
      touchpad = touchpad || (m_touchpadForTest != nullptr && pointer->device == &m_touchpadForTest->base);
#endif
      add(pointer->device, touchpad ? DSK_SETTINGS_MANAGER_V1_KIND_TOUCHPAD : DSK_SETTINGS_MANAGER_V1_KIND_MOUSE);
    }
    for (const auto& touch : m_touchDevices) {
      add(touch->device, DSK_SETTINGS_MANAGER_V1_KIND_TOUCH);
    }
    for (const auto& tablet : m_tabletDevices) {
      add(tablet->device, DSK_SETTINGS_MANAGER_V1_KIND_TABLET);
    }
    return devices;
  }

  void Server::inputDevicesChanged() {
    applyTouchConfigs(); // the last mouse or touchpad may have come or gone
    if (m_desktopSettingsManager != nullptr) {
      m_desktopSettingsManager->devicesChanged();
    }
  }

  void Server::onNewInput(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newInput);
    auto* device = static_cast<wlr_input_device*>(data);
    switch (device->type) {
    case WLR_INPUT_DEVICE_KEYBOARD:
      self->addKeyboard(device);
      break;
    case WLR_INPUT_DEVICE_POINTER:
      self->addPointer(device);
      break;
    case WLR_INPUT_DEVICE_TOUCH:
      self->addTouch(device);
      break;
    case WLR_INPUT_DEVICE_TABLET:
      self->addTablet(device);
      break;
    case WLR_INPUT_DEVICE_TABLET_PAD:
      self->addTabletPad(device);
      break;
    case WLR_INPUT_DEVICE_SWITCH:
      self->addSwitch(device);
      break;
    default:
      break;
    }
    self->updateSeatCapabilities();
  }

  void Server::onNewPointerConstraint(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newPointerConstraint);
    self->m_cursor->handleNewConstraint(static_cast<wlr_pointer_constraint_v1*>(data));
  }

  void Server::onNewVirtualKeyboard(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newVirtualKeyboard);
    auto* keyboard = static_cast<wlr_virtual_keyboard_v1*>(data);
    if (keyboard->keyboard.keymap != nullptr) {
      self->addKeyboard(&keyboard->keyboard.base);
      self->updateSeatCapabilities();
      return;
    }

    // Virtual-keyboard creation and keymap upload are separate protocol
    // requests. Do not expose the device until it has a usable map, otherwise
    // wlroots broadcasts a transient no-keymap event to every keyboard client.
    auto* pending = new PendingVirtualKeyboard{
        .server = self,
        .keyboard = &keyboard->keyboard,
    };
    pending->keymap.notify = onPendingVirtualKeyboardKeymap;
    wl_signal_add(&keyboard->keyboard.events.keymap, &pending->keymap);
    pending->destroy.notify = onPendingVirtualKeyboardDestroy;
    wl_signal_add(&keyboard->keyboard.base.events.destroy, &pending->destroy);
  }

  void Server::onPendingVirtualKeyboardKeymap(wl_listener* listener, void* /*data*/) {
    PendingVirtualKeyboard* pending;
    pending = wl_container_of(listener, pending, keymap);
    if (pending->keyboard->keymap == nullptr) {
      return;
    }

    Server* server = pending->server;
    wlr_input_device* device = &pending->keyboard->base;
    destroyPendingVirtualKeyboard(pending);
    server->addKeyboard(device);
    server->updateSeatCapabilities();
  }

  void Server::onPendingVirtualKeyboardDestroy(wl_listener* listener, void* /*data*/) {
    PendingVirtualKeyboard* pending;
    pending = wl_container_of(listener, pending, destroy);
    destroyPendingVirtualKeyboard(pending);
  }

  void Server::destroyPendingVirtualKeyboard(PendingVirtualKeyboard* pending) {
    wl_list_remove(&pending->keymap.link);
    wl_list_remove(&pending->destroy.link);
    delete pending;
  }

  void Server::onNewVirtualPointer(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newVirtualPointer);
    auto* event = static_cast<wlr_virtual_pointer_v1_new_pointer_event*>(data);
    auto* vpointer = event->new_pointer;

    auto device = std::make_unique<VirtualPointerDevice>();
    device->server = self;
    device->vpointer = vpointer;
    device->destroy.notify = onVirtualPointerDestroy;
    wl_resource_add_destroy_listener(vpointer->resource, &device->destroy);

    // Attach to the cursor exactly like a physical pointer (see addPointer), so a virtual pointer runs the same Cursor
    // pipeline: hover, click-to-focus, mouse binds, and interactive move and resize.
    self->m_cursor->attachInputDevice(&vpointer->pointer.base);
    // A pointer created for an output (as Link's remote control does for the monitor a phone shows) moves only on it.
    if (event->suggested_output != nullptr) {
      self->m_cursor->mapInputToOutput(&vpointer->pointer.base, event->suggested_output);
    }

    self->m_virtualPointers.push_back(std::move(device));
  }

  void Server::onVirtualPointerDestroy(wl_listener* listener, void* /*data*/) {
    VirtualPointerDevice* device;
    device = wl_container_of(listener, device, destroy);
    // wlr_cursor detaches the device itself when the pointer is destroyed.
    wl_list_remove(&device->destroy.link);
    if (device->server->m_hoverClicker != nullptr) {
      device->server->m_hoverClicker->reset();
    }
    if (device->server->m_largeText != nullptr) {
      device->server->m_largeText->pointerRemoved();
    }
    if (device->server->m_cursor != nullptr) {
      device->server->m_cursor->inputDeviceGone(&device->vpointer->pointer.base);
    }
    std::erase_if(device->server->m_virtualPointers, [device](const std::unique_ptr<VirtualPointerDevice>& ptr) {
      return ptr.get() == device;
    });
  }

#ifdef ANDROMEDA_TEST_IPC
  namespace {
    constexpr wlr_keyboard_impl kSeatKeyboardForTestImpl{.name = "harness seat keyboard", .led_update = nullptr};
  } // namespace

  void Server::SeatKeyboardForTestDeleter::operator()(wlr_keyboard* keyboard) const {
    wlr_keyboard_finish(keyboard);
    delete keyboard;
  }

  void Server::injectSeatKeyForTest(uint32_t keycode, bool pressed) {
    if (m_seatKeyboardForTest == nullptr) {
      m_seatKeyboardForTest.reset(new wlr_keyboard{});
      wlr_keyboard_init(m_seatKeyboardForTest.get(), &kSeatKeyboardForTestImpl, "harness seat keyboard");
      wl_signal_emit_mutable(&m_backend->events.new_input, &m_seatKeyboardForTest->base);
    }
    wlr_keyboard_key_event event{
        .time_msec = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count()
        ),
        .keycode = keycode,
        .update_state = true,
        .state = pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED,
    };
    wlr_keyboard_notify_key(m_seatKeyboardForTest.get(), &event);
  }

  namespace {
    constexpr wlr_touch_impl kTouchForTestImpl{.name = "harness touchscreen"};
    constexpr wlr_pointer_impl kMouseForTestImpl{.name = "harness mouse"};
    constexpr wlr_pointer_impl kTouchpadForTestImpl{.name = "harness touchpad"};
  } // namespace

  void Server::TouchForTestDeleter::operator()(wlr_touch* touch) const {
    wlr_touch_finish(touch);
    delete touch;
  }

  void Server::MouseForTestDeleter::operator()(wlr_pointer* pointer) const {
    wlr_pointer_finish(pointer);
    delete pointer;
  }

  void Server::connectTouchForTest(bool connected) {
    if (connected == (m_touchForTest != nullptr)) {
      return;
    }
    m_touchForTest.reset();
    if (connected) {
      m_touchForTest.reset(new wlr_touch{});
      wlr_touch_init(m_touchForTest.get(), &kTouchForTestImpl, "harness touchscreen");
      wl_signal_emit_mutable(&m_backend->events.new_input, &m_touchForTest->base);
    }
  }

  void Server::connectMouseForTest(bool connected) {
    if (connected == (m_mouseForTest != nullptr)) {
      return;
    }
    m_mouseForTest.reset();
    if (connected) {
      m_mouseForTest.reset(new wlr_pointer{});
      wlr_pointer_init(m_mouseForTest.get(), &kMouseForTestImpl, "harness mouse");
      wl_signal_emit_mutable(&m_backend->events.new_input, &m_mouseForTest->base);
    }
  }

  void Server::connectTouchpadForTest(bool connected) {
    if (connected == (m_touchpadForTest != nullptr)) {
      return;
    }
    m_touchpadForTest.reset();
    if (connected) {
      m_touchpadForTest.reset(new wlr_pointer{});
      wlr_pointer_init(m_touchpadForTest.get(), &kTouchpadForTestImpl, "harness touchpad");
      wl_signal_emit_mutable(&m_backend->events.new_input, &m_touchpadForTest->base);
    }
  }

  bool Server::tapForTest(double x, double y) {
    if (m_touchForTest == nullptr) {
      return false;
    }
    injectTouchForTest(true, x, y);
    injectTouchForTest(false, x, y);
    return true;
  }

  void Server::injectTouchForTest(bool down, double x, double y) {
    connectTouchForTest(true);
    wlr_touch* touch = m_touchForTest.get();
    const auto now = static_cast<uint32_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count()
    );
    if (down) {
      wlr_touch_down_event event{.touch = touch, .time_msec = now, .touch_id = 0, .x = x, .y = y};
      wl_signal_emit_mutable(&touch->events.down, &event);
    } else {
      wlr_touch_up_event event{.touch = touch, .time_msec = now, .touch_id = 0};
      wl_signal_emit_mutable(&touch->events.up, &event);
    }
    wl_signal_emit_mutable(&touch->events.frame, nullptr);
  }
#endif

  void Server::addKeyboard(wlr_input_device* device) {
    const bool seatHasKeyboard = m_seat->keyboard() != nullptr;
    auto entry = std::make_unique<Keyboard>(*this, device);
    Keyboard* keyboard = entry.get();
    m_keyboards.push_back(std::move(entry));

    if (!keyboard->virtualDevice()) {
      if (m_keyboardLayoutSource == nullptr) {
        m_keyboardLayoutSource = keyboard;
        // Locked since the start, before any keyboard was there.
        if (sessionLocked()) {
          usePasswordLayout();
        }
      } else {
        keyboard->syncLayoutFrom(*m_keyboardLayoutSource);
      }
      notifyKeyboardLayoutIpc();
    }

    // Pending virtual keyboards are promoted only after their first keymap.
    // Keep the same guard for physical-keymap setup failures so wlroots never
    // broadcasts a transient no-keymap event from this path.
    if (!seatHasKeyboard && keyboard->wlr()->keymap != nullptr) {
      m_seat->setKeyboard(keyboard->wlr());
    }
    m_keyboardLeds->add(keyboard->wlr(), keyboard->virtualDevice(), inputSettings().keyboard.numlockToggle);
    if (m_inputCapture != nullptr && !keyboard->virtualDevice()) {
      m_inputCapture->addKeyboard(keyboard->wlr());
    }
  }

  bool Server::cycleKeyboardLayout() {
    if (m_keyboardLayoutSource != nullptr && m_keyboardLayoutSource->cycleLayout()) {
      return true;
    }
    for (const auto& keyboard : m_keyboards) {
      if (keyboard.get() != m_keyboardLayoutSource && keyboard->cycleLayout()) {
        return true;
      }
    }
    return false;
  }

  void Server::syncKeyboardLayout(Keyboard* source) {
    for (const auto& keyboard : m_keyboards) {
      if (keyboard.get() != source) {
        keyboard->syncLayoutFrom(*source);
      }
    }
  }

  void Server::keyboardLayoutChanged(Keyboard* origin) {
    m_keyboardLayoutSource = origin;
    syncKeyboardLayout(origin);
    notifyKeyboardLayoutIpc();
  }

  std::optional<Server::KeyboardLayoutState> Server::keyboardLayoutState() const {
    const Keyboard* source = m_keyboardLayoutSource;
    auto usable = [](const Keyboard* keyboard) {
      return keyboard != nullptr
          && !keyboard->virtualDevice()
          && keyboard->wlr()->keymap != nullptr
          && keyboard->wlr()->xkb_state != nullptr;
    };
    if (!usable(source)) {
      source = nullptr;
      for (const auto& keyboard : m_keyboards) {
        if (usable(keyboard.get())) {
          source = keyboard.get();
          break;
        }
      }
    }
    if (source == nullptr) {
      return std::nullopt;
    }

    wlr_keyboard* wlrKeyboard = source->wlr();
    KeyboardLayoutState state;
    state.keymap = wlrKeyboard->keymap;
    const xkb_layout_index_t count = xkb_keymap_num_layouts(wlrKeyboard->keymap);
    state.names.reserve(count);
    for (xkb_layout_index_t i = 0; i < count; ++i) {
      const char* name = xkb_keymap_layout_get_name(wlrKeyboard->keymap, i);
      state.names.emplace_back(name != nullptr ? name : "");
    }
    state.currentIndex = xkb_state_serialize_layout(wlrKeyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    return state;
  }

  void Server::notifyKeyboardLayoutIpc() {
    if (m_ipc != nullptr) {
      m_ipc->notifyKeyboardLayoutChanged();
    }
  }

  void Server::addPointer(wlr_input_device* device) {
    auto pointer = std::make_unique<PointerDevice>();
    pointer->server = this;
    pointer->device = device;
    pointer->destroy.notify = onPointerDestroy;
    wl_signal_add(&device->events.destroy, &pointer->destroy);
    applyPointerConfig(device);
    m_cursor->attachInputDevice(device);
    m_pointers.push_back(std::move(pointer));
    scheduleTabletUse();
  }

  void Server::addTouch(wlr_input_device* device) {
    auto touch = std::make_unique<TouchDevice>();
    touch->server = this;
    touch->device = device;
    touch->destroy.notify = onTouchDestroy;
    wl_signal_add(&device->events.destroy, &touch->destroy);
    m_cursor->attachInputDevice(device);
    applyTouchConfig(*touch);
    m_touchDevices.push_back(std::move(touch));
    remapTouches();
    scheduleTabletUse();
    kLog.info("input: added touch device '{}'", deviceName(device));
  }

  void Server::onTouchDestroy(wl_listener* listener, void* /*data*/) {
    TouchDevice* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    if (server->m_hoverClicker != nullptr) {
      server->m_hoverClicker->reset();
    }
    wl_list_remove(&watch->destroy.link);
    std::erase_if(server->m_touchDevices, [watch](const std::unique_ptr<TouchDevice>& entry) {
      return entry.get() == watch;
    });
    server->scheduleTabletUse();
    server->updateSeatCapabilities();
  }

  void Server::addSwitch(wlr_input_device* device) {
    auto entry = std::make_unique<SwitchDevice>();
    entry->server = this;
    entry->device = device;
    if (wlr_input_device_is_libinput(device) != 0) {
      if (libinput_device* handle = wlr_libinput_get_device_handle(device);
          handle != nullptr && libinput_device_switch_has_switch(handle, LIBINPUT_SWITCH_LID) == 1) {
        // libinput defines OFF as the initial logical state and emits no event
        // to confirm it. Its queued initial ON event, when present, is handled
        // before the event loop reaches the reconciliation idle callback.
        entry->lidSource = m_lidState.addSource(LidState::Open);
      }
      // Off until its queued initial event says otherwise, as for the lid.
      if (libinput_device* handle = wlr_libinput_get_device_handle(device);
          handle != nullptr && libinput_device_switch_has_switch(handle, LIBINPUT_SWITCH_TABLET_MODE) == 1) {
        entry->tabletMode = false;
        scheduleTabletUse();
      }
    }
    entry->destroy.notify = onSwitchDestroy;
    wl_signal_add(&device->events.destroy, &entry->destroy);
    entry->toggle.notify = onSwitchToggle;
    wl_signal_add(&wlr_switch_from_input_device(device)->events.toggle, &entry->toggle);
    const bool tracksLid = entry->lidSource.has_value();
    m_switchDevices.push_back(std::move(entry));
    if (tracksLid) {
      scheduleLidStateReconcile();
    }
    kLog.info("input: added switch device '{}'", deviceName(device));
  }

  void Server::onSwitchDestroy(wl_listener* listener, void* /*data*/) {
    SwitchDevice* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wl_list_remove(&watch->destroy.link);
    wl_list_remove(&watch->toggle.link);
    if (watch->lidSource) {
      server->lidSourceRemoved(*watch->lidSource, !server->sessionActive());
    }
    std::erase_if(server->m_switchDevices, [watch](const std::unique_ptr<SwitchDevice>& entry) {
      return entry.get() == watch;
    });
    server->scheduleTabletUse();
  }

  void Server::onSwitchToggle(wl_listener* listener, void* data) {
    SwitchDevice* watch;
    watch = wl_container_of(listener, watch, toggle);
    const auto* event = static_cast<wlr_switch_toggle_event*>(data);
    if (event->switch_type == WLR_SWITCH_TYPE_TABLET_MODE) {
      watch->tabletMode = event->switch_state == WLR_SWITCH_STATE_ON;
      watch->server->scheduleTabletUse();
      return;
    }
    if (event->switch_type != WLR_SWITCH_TYPE_LID) {
      return;
    }
    Server* server = watch->server;
    const LidState state = event->switch_state == WLR_SWITCH_STATE_ON ? LidState::Closed : LidState::Open;
    if (watch->lidSource) {
      server->m_lidState.updateSource(*watch->lidSource, state);
    } else {
      // Non-libinput switch devices have no capability query. Their first LID
      // event proves that they are a logical lid source.
      watch->lidSource = server->m_lidState.addSource(state);
    }
    server->scheduleLidStateReconcile();
  }

  void Server::scheduleLidStateReconcile() {
    if (m_sessionState.stopping() || m_lidStateReconcileIdle != nullptr) {
      return;
    }
    m_lidStateReconcileIdle =
        wl_event_loop_add_idle(wl_display_get_event_loop(m_device.display()), onLidStateReconcileIdle, this);
    if (m_lidStateReconcileIdle == nullptr) {
      kLog.error("failed to register lid-state reconciliation idle source");
    }
  }

  void Server::onLidStateReconcileIdle(void* data) {
    auto* server = static_cast<Server*>(data);
    server->m_lidStateReconcileIdle = nullptr;
    server->reconcileLidState();
  }

  void Server::reconcileLidState() {
    // A lid switch that came back holds again only from here, after its state is published: an earlier hold pass would
    // read the state from before the switch went away.
    if (m_lidState.hasSources() && std::exchange(m_lidSourcesLost, false)) {
      scheduleLidHoldReconcile();
    }
    const std::optional<LidState> transition = m_lidState.takeTransition();
    if (!transition) {
      return;
    }
    scheduleLidHoldReconcile();
    if (*transition == LidState::Closed) {
      kLog.info("lid closed");
      if (!eventSettings().lidClose.empty()) {
        spawn(eventSettings().lidClose.c_str(), "events.lid_close");
      }
    } else {
      kLog.info("lid opened");
      // Opening the lid is the user coming back: it wakes the screens like a key press.
      notifyInputActivity();
      if (!eventSettings().lidOpen.empty()) {
        spawn(eventSettings().lidOpen.c_str(), "events.lid_open");
      }
    }
  }

  void Server::lidSourceRemoved(LidStateCoordinator::SourceId source, bool suspended) {
    m_lidState.removeSource(source);
    scheduleLidStateReconcile();
    // A libinput suspend removes every device while the session is inactive; that keeps the hold.
    if (!suspended && !m_lidState.hasSources()) {
      m_lidSourcesLost = true;
      scheduleLidHoldReconcile();
    }
  }

  void Server::lidSessionResumed() {
    if (m_lidSourcesLost || m_lidState.hasSources() || m_lidState.published() != LidState::Closed) {
      return;
    }
    if (m_lidResumeTimer == nullptr) {
      m_lidResumeTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_device.display()), onLidResumeTimer, this);
      if (m_lidResumeTimer == nullptr) {
        kLog.error("failed to register the lid resume timer");
        return;
      }
    }
    wl_event_source_timer_update(m_lidResumeTimer, kLidResumeGraceMs);
  }

  int Server::onLidResumeTimer(void* data) {
    auto* server = static_cast<Server*>(data);
    if (server->sessionActive() && !server->m_lidState.hasSources() && !server->m_lidSourcesLost) {
      kLog.info("no lid switch came back after the session resumed; the lid holds no panel");
      server->m_lidSourcesLost = true;
      server->scheduleLidHoldReconcile();
    }
    return 0;
  }

#ifdef ANDROMEDA_TEST_IPC
  void Server::removeLidForTest() {
    if (const auto source = std::exchange(m_testLidSource, std::nullopt)) {
      lidSourceRemoved(*source, /*suspended=*/false);
    }
  }

  void Server::suspendLidForTest() {
    if (const auto source = std::exchange(m_testLidSource, std::nullopt)) {
      lidSourceRemoved(*source, /*suspended=*/true);
    }
  }

  void Server::setTabletForTest(bool tablet) {
    m_testTablet = tablet;
    onTabletUseTimer(this);
  }

  void Server::setPanelEdgeForTest(PanelEdgeUp edge) {
    m_testPanelEdge = edge;
    scheduleLidHoldReconcile();
  }

  void Server::setLidForTest(LidState state) {
    if (m_testLidSource) {
      m_lidState.updateSource(*m_testLidSource, state);
    } else {
      m_testLidSource = m_lidState.addSource(state);
    }
    m_lidState.setReady();
    scheduleLidStateReconcile();
  }
#endif

  void Server::addTablet(wlr_input_device* device) {
    auto tablet = std::make_unique<TabletDevice>();
    tablet->server = this;
    tablet->device = device;
    tablet->v2 = wlr_tablet_create(m_tabletManager, m_seat->wlr(), device);
    tablet->destroy.notify = onTabletDestroy;
    wl_signal_add(&device->events.destroy, &tablet->destroy);
    m_cursor->attachInputDevice(device);
    applyTabletConfig(*tablet);
    m_tabletDevices.push_back(std::move(tablet));
    pairTabletPads();
    kLog.info("input: added tablet '{}'", deviceName(device));
  }

  void Server::applyTabletConfig(TabletDevice& tablet) {
    if (wlr_input_device_is_libinput(tablet.device) == 0) {
      kLog.debug("input: tablet '{}' is not a libinput device; tablet settings skipped", deviceName(tablet.device));
      return;
    }
    libinput_device* libinputDevice = wlr_libinput_get_device_handle(tablet.device);
    if (libinputDevice == nullptr) {
      return;
    }
    const InputSettings::Tablet& cfg = inputSettings().tablet;
    if ((libinput_device_config_send_events_get_modes(libinputDevice) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) != 0) {
      libinput_device_config_send_events_set_mode(
          libinputDevice, cfg.enabled ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
      );
    } else if (!cfg.enabled) {
      kLog.warn("input: '{}' cannot be disabled", deviceName(tablet.device));
    }
    if (libinput_device_config_left_handed_is_available(libinputDevice) != 0
        && libinput_device_config_left_handed_set(libinputDevice, cfg.leftHanded) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
      kLog.warn("input: failed to apply input.tablet.left_handed to '{}'", deviceName(tablet.device));
    }
    if (libinput_device_config_calibration_has_matrix(libinputDevice) != 0) {
      if (cfg.calibrationMatrix.has_value()) {
        libinput_device_config_calibration_set_matrix(libinputDevice, cfg.calibrationMatrix->data());
      } else {
        // Removing the key on reload restores the device default.
        float matrix[6] = {};
        libinput_device_config_calibration_get_default_matrix(libinputDevice, matrix);
        libinput_device_config_calibration_set_matrix(libinputDevice, matrix);
      }
    }
    remapTablets();
  }

  bool Server::touchscreensOwn(wlr_input_device* pointer) const {
    libinput_device* handle = wlr_input_device_is_libinput(pointer) ? wlr_libinput_get_device_handle(pointer) : nullptr;
    return handle != nullptr && std::ranges::any_of(m_touchDevices, [handle](const auto& touch) {
      libinput_device* screen =
          wlr_input_device_is_libinput(touch->device) ? wlr_libinput_get_device_handle(touch->device) : nullptr;
      return screen != nullptr && libinput_device_get_device_group(screen) == libinput_device_get_device_group(handle);
    });
  }

  bool Server::pointerSwitchedOn(wlr_input_device* pointer) const {
#ifdef ANDROMEDA_TEST_IPC
    if (m_touchpadForTest != nullptr && pointer == &m_touchpadForTest->base) {
      return inputSettings().touchpad.enabled;
    }
#endif
    // The device's own state rather than the settings: one that cannot be switched off still works.
    libinput_device* handle = wlr_input_device_is_libinput(pointer) ? wlr_libinput_get_device_handle(pointer) : nullptr;
    return handle == nullptr
        || (libinput_device_config_send_events_get_mode(handle) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) == 0;
  }

  bool Server::touchOn() const {
    // A folded 2-in-1 has its keyboard and touchpad behind the screen, where libinput silences them.
    return inputSettings().touch.enabled || m_tabletUse || std::ranges::none_of(m_pointers, [this](const auto& pointer) {
      return pointerSwitchedOn(pointer->device) && !touchscreensOwn(pointer->device);
    });
  }

  void Server::applyTouchConfigs() {
    for (const auto& touch : m_touchDevices) {
      applyTouchConfig(*touch);
    }
  }

  void Server::applyTouchConfig(TouchDevice& touch) {
    if (wlr_input_device_is_libinput(touch.device) == 0) {
      kLog.debug("input: touch device '{}' is not a libinput device; touch settings skipped", deviceName(touch.device));
      return;
    }
    libinput_device* libinputDevice = wlr_libinput_get_device_handle(touch.device);
    if (libinputDevice == nullptr) {
      return;
    }
    // A touchscreen libinput cannot switch off stays silent all the same: the cursor drops its touches.
    if ((libinput_device_config_send_events_get_modes(libinputDevice) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) != 0) {
      libinput_device_config_send_events_set_mode(
          libinputDevice, touchOn() ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
      );
    }
  }

  void Server::addTabletPad(wlr_input_device* device) {
    auto pad = std::make_unique<TabletPadDevice>();
    pad->server = this;
    pad->device = device;
    pad->v2 = wlr_tablet_pad_create(m_tabletManager, m_seat->wlr(), device);
    wlr_tablet_pad* wlrPad = wlr_tablet_pad_from_input_device(device);
    pad->destroy.notify = onTabletPadDestroy;
    wl_signal_add(&device->events.destroy, &pad->destroy);
    pad->button.notify = onTabletPadButton;
    wl_signal_add(&wlrPad->events.button, &pad->button);
    pad->ring.notify = onTabletPadRing;
    wl_signal_add(&wlrPad->events.ring, &pad->ring);
    pad->strip.notify = onTabletPadStrip;
    wl_signal_add(&wlrPad->events.strip, &pad->strip);
    applyTabletPadConfig(*pad);
    m_tabletPads.push_back(std::move(pad));
    pairTabletPads();
    // Deliver an initial enter to the keyboard-focused surface so a client
    // already holding focus gets the pad without a focus change.
    if (wlr_surface* focused = m_seat->wlr()->keyboard_state.focused_surface;
        focused != nullptr && m_tabletPads.back()->tablet != nullptr) {
      TabletPadDevice* entry = m_tabletPads.back().get();
      entry->enteredSurface = focused;
      wlr_tablet_v2_tablet_pad_notify_enter(entry->v2, entry->tablet->v2, focused);
    }
    kLog.info("input: added tablet pad '{}'", deviceName(device));
  }

  void Server::applyTabletPadConfig(TabletPadDevice& pad) {
    if (wlr_input_device_is_libinput(pad.device) == 0) {
      return;
    }
    libinput_device* libinputDevice = wlr_libinput_get_device_handle(pad.device);
    if (libinputDevice == nullptr) {
      return;
    }
    const bool enabled = inputSettings().tablet.enabled;
    if ((libinput_device_config_send_events_get_modes(libinputDevice) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) != 0) {
      libinput_device_config_send_events_set_mode(
          libinputDevice, enabled ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
      );
    } else if (!enabled) {
      kLog.warn("input: '{}' cannot be disabled", deviceName(pad.device));
    }
  }

  void Server::pairTabletPads() {
    for (const auto& pad : m_tabletPads) {
      TabletDevice* match = nullptr;
      for (const auto& candidate : m_tabletDevices) {
        if (wlr_input_device_is_libinput(pad->device) != 0 && wlr_input_device_is_libinput(candidate->device) != 0) {
          libinput_device* padHandle = wlr_libinput_get_device_handle(pad->device);
          libinput_device* tabletHandle = wlr_libinput_get_device_handle(candidate->device);
          if (padHandle != nullptr
              && tabletHandle != nullptr
              && libinput_device_get_device_group(padHandle) == libinput_device_get_device_group(tabletHandle)) {
            match = candidate.get();
            break;
          }
        }
      }
      if (match == nullptr && m_tabletDevices.size() == 1) {
        match = m_tabletDevices.front().get();
      }
      pad->tablet = match;
    }
  }

  void Server::remapTablets() {
    const InputSettings::Tablet& cfg = inputSettings().tablet;
    for (const auto& tablet : m_tabletDevices) {
      wlr_box region{};
      wlr_output* output = nullptr;
      if (cfg.mapToFocusedWindow) {
        if (View* view = View::fromSurface(m_seat->wlr()->keyboard_state.focused_surface)) {
          const wlr_box geo = view->committedContentBox();
          if (geo.width > 0 && geo.height > 0) {
            // Where the window is shown, which the keyboard's lift moves.
            const int shownY = view->layoutTargetY() - view->placementRoot()->lift();
            region = {view->layoutTargetX(), shownY, geo.width, geo.height};
          }
        }
      }
      if (wlr_box_empty(&region) && (cfg.mapToFocusedWindow || cfg.mapToFocusedOutput)) {
        if (Output* out = focusedOutput()) {
          output = out->wlr();
        }
      }
      if (wlr_box_empty(&region) && output == nullptr && !cfg.mapToOutput.empty()) {
        if (Output* out = outputFromName(cfg.mapToOutput)) {
          output = out->wlr();
        }
      }
      // A pen on the laptop's own panel follows that panel, so it turns with it.
      if (wlr_box_empty(&region) && output == nullptr && cfg.mapToOutput.empty() && penOnPanel(*tablet->device)) {
        if (Output* panel = defaultTouchOutput(outputs(), nullptr); panel != nullptr && panel->onDesktop()) {
          output = panel->wlr();
        }
      }
      wlr_cursor_map_input_to_region(m_cursor->wlr(), tablet->device, &region);
      wlr_cursor_map_input_to_output(m_cursor->wlr(), tablet->device, output);
    }
  }

  void Server::remapTouches() {
    const InputSettings::Touch& cfg = inputSettings().touch;
    for (const auto& touch : m_touchDevices) {
      // wlroots leaves output_name unset for libinput devices; fall back to libinput's WL_OUTPUT udev property.
      const char* reported = wlr_touch_from_input_device(touch->device)->output_name;
      if (reported == nullptr && wlr_input_device_is_libinput(touch->device)) {
        reported = libinput_device_get_output_name(wlr_libinput_get_device_handle(touch->device));
      }
      Output* panel = !cfg.mapToOutput.empty() ? outputFromName(cfg.mapToOutput) : defaultTouchOutput(outputs(), reported);
      wlr_box region{};
      wlr_output* output = nullptr;
      if (const Output* source = panel != nullptr ? panel->mirrorSource() : nullptr) {
        const wlr_output* target = panel->wlr();
        region = mirrorInputRegion(
            source->layoutBox(), source->wlr()->width, source->wlr()->height, source->wlr()->transform, target->width,
            target->height, target->transform
        );
      } else if (panel != nullptr && panel->onDesktop()) {
        output = panel->wlr();
      }
      wlr_cursor_map_input_to_region(m_cursor->wlr(), touch->device, &region);
      wlr_cursor_map_input_to_output(m_cursor->wlr(), touch->device, output);
    }
  }

  wlr_tablet_v2_tablet* Server::tabletV2FromWlr(const wlr_tablet* tablet) const {
    if (tablet == nullptr) {
      return nullptr;
    }
    for (const auto& entry : m_tabletDevices) {
      if (&tablet->base == entry->device) {
        return entry->v2;
      }
    }
    return nullptr;
  }

  void Server::onTabletDestroy(wl_listener* listener, void* /*data*/) {
    TabletDevice* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wl_list_remove(&watch->destroy.link);
    if (server->m_hoverClicker != nullptr) {
      server->m_hoverClicker->reset();
    }
    if (server->m_largeText != nullptr) {
      server->m_largeText->pointerRemoved();
    }
    for (const auto& pad : server->m_tabletPads) {
      if (pad->tablet != watch) {
        continue;
      }
      if (pad->enteredSurface != nullptr) {
        wlr_tablet_v2_tablet_pad_notify_leave(pad->v2, pad->enteredSurface);
        pad->enteredSurface = nullptr;
      }
      pad->tablet = nullptr;
    }
    std::erase_if(server->m_tabletDevices, [watch](const std::unique_ptr<TabletDevice>& entry) {
      return entry.get() == watch;
    });
    server->pairTabletPads();
    server->inputDevicesChanged();
  }

  void Server::onTabletPadButton(wl_listener* listener, void* data) {
    TabletPadDevice* watch;
    watch = wl_container_of(listener, watch, button);
    auto* event = static_cast<wlr_tablet_pad_button_event*>(data);
    if (event->state == WLR_BUTTON_PRESSED) {
      watch->server->notifyInputActivity();
    } else {
      watch->server->notifyIdleActivity();
    }
    wlr_tablet_v2_tablet_pad_notify_button(
        watch->v2, event->button, event->time_msec,
        event->state == WLR_BUTTON_PRESSED ? ZWP_TABLET_PAD_V2_BUTTON_STATE_PRESSED
                                           : ZWP_TABLET_PAD_V2_BUTTON_STATE_RELEASED
    );
  }

  void Server::onTabletPadRing(wl_listener* listener, void* data) {
    TabletPadDevice* watch;
    watch = wl_container_of(listener, watch, ring);
    auto* event = static_cast<wlr_tablet_pad_ring_event*>(data);
    if (event->position < 0) {
      watch->server->notifyIdleActivity();
    } else {
      watch->server->notifyInputActivity();
    }
    wlr_tablet_v2_tablet_pad_notify_ring(
        watch->v2, event->ring, event->position, event->source == WLR_TABLET_PAD_RING_SOURCE_FINGER, event->time_msec
    );
  }

  void Server::onTabletPadStrip(wl_listener* listener, void* data) {
    TabletPadDevice* watch;
    watch = wl_container_of(listener, watch, strip);
    auto* event = static_cast<wlr_tablet_pad_strip_event*>(data);
    if (event->position < 0) {
      watch->server->notifyIdleActivity();
    } else {
      watch->server->notifyInputActivity();
    }
    wlr_tablet_v2_tablet_pad_notify_strip(
        watch->v2, event->strip, event->position, event->source == WLR_TABLET_PAD_STRIP_SOURCE_FINGER, event->time_msec
    );
  }

  void Server::onPadKeyboardFocusChange(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_padKeyboardFocusChange);
    auto* event = static_cast<wlr_seat_keyboard_focus_change_event*>(data);
    for (const auto& pad : self->m_tabletPads) {
      if (pad->tablet == nullptr) {
        continue;
      }
      if (pad->enteredSurface != nullptr) {
        wlr_tablet_v2_tablet_pad_notify_leave(pad->v2, pad->enteredSurface);
        pad->enteredSurface = nullptr;
      }
      if (event->new_surface != nullptr) {
        pad->enteredSurface = event->new_surface;
        wlr_tablet_v2_tablet_pad_notify_enter(pad->v2, pad->tablet->v2, event->new_surface);
      }
    }
  }

  void Server::onTabletPadDestroy(wl_listener* listener, void* /*data*/) {
    TabletPadDevice* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wl_list_remove(&watch->destroy.link);
    wl_list_remove(&watch->button.link);
    wl_list_remove(&watch->ring.link);
    wl_list_remove(&watch->strip.link);
    if (watch->enteredSurface != nullptr) {
      wlr_tablet_v2_tablet_pad_notify_leave(watch->v2, watch->enteredSurface);
    }
    std::erase_if(server->m_tabletPads, [watch](const std::unique_ptr<TabletPadDevice>& entry) {
      return entry.get() == watch;
    });
    server->pairTabletPads();
  }

  bool Server::setKeyboardLayout(std::string_view layout) {
    if (layout.empty()) {
      return false;
    }
    Keyboard* source = nullptr;
    if (m_keyboardLayoutSource != nullptr && m_keyboardLayoutSource->setLayoutByName(layout)) {
      source = m_keyboardLayoutSource;
    } else {
      for (const auto& keyboard : m_keyboards) {
        if (keyboard.get() != m_keyboardLayoutSource && keyboard->setLayoutByName(layout)) {
          source = keyboard.get();
          break;
        }
      }
    }
    if (source == nullptr) {
      return false;
    }
    m_keyboardLayoutSource = source;
    syncKeyboardLayout(source);
    notifyKeyboardLayoutIpc();
    return true;
  }

  void Server::usePasswordLayout() {
    const auto state = keyboardLayoutState();
    if (!state.has_value()) {
      return;
    }
    const xkb_layout_index_t group = passwordLayoutGroup(state->keymap, state->currentIndex);
    if (group != state->currentIndex && setKeyboardLayout(state->names[group]) && m_layoutBeforeLock.empty()) {
      m_layoutBeforeLock = state->names[state->currentIndex];
    }
  }

  void Server::notifyKeyboardEnter(wlr_surface* surface) { notifyKeyboardEnter(surface, KeyboardGrab::Respect); }

  void Server::notifyKeyboardEnter(wlr_surface* surface, KeyboardGrab grab) {
    if (m_inputCapture != nullptr && (m_inputCapture->capabilities() & 1U) != 0) {
      return;
    }
    wlr_seat* seat = m_seat->wlr();
    wlr_surface* previous = seat->keyboard_state.focused_surface;
    const bool leavesXwayland = m_xwayland != nullptr
        && previous != nullptr
        && wlr_xwayland_surface_try_from_wlr_surface(previous) != nullptr
        && surface != nullptr
        && wlr_xwayland_surface_try_from_wlr_surface(surface) == nullptr;

    if (inputSettings().keyboard.trackLayout == TrackLayout::Window) {
      if (const auto state = keyboardLayoutState();
          state.has_value() && state->currentIndex < state->names.size() && !state->names.empty()) {
        const std::string_view current = state->names[state->currentIndex];
        if (!current.empty()) {
          m_surfaceLayouts.remember(seat->keyboard_state.focused_surface, current);
          if (surface != nullptr) {
            const std::optional<std::string_view> recalled = m_surfaceLayouts.recall(surface);
            const std::string_view first = state->names[sessionLocked() ? passwordLayoutGroup(state->keymap, 0) : 0];
            const std::string_view target = recalled.value_or(first);
            if (!target.empty() && target != current) {
              // Drop focus before changing the group so the outgoing client
              // cannot receive the incoming surface's modifier state.
              wlr_seat_keyboard_notify_clear_focus(seat);
              if (!setKeyboardLayout(target) && recalled.has_value()) {
                m_surfaceLayouts.forget(surface);
                setKeyboardLayout(state->names.front());
              }
            }
          }
        }
      }
    }

    if (surface != nullptr) {
      View* focusedView = View::fromSurface(wlr_surface_get_root_surface(surface));
      if (focusedView != nullptr) {
        qos::registry().focusedPid = focusedView->pid();
      }
      if (m_qos != nullptr) {
        m_qos->focus(focusedView != nullptr ? focusedView->pid() : surfaceClientPid(surface));
      }
    }

    // An active grab's enter handler decides where focus goes; an xdg_popup grab ignores it entirely.
    const auto enter =
        [seat,
         grab](wlr_surface* target, const uint32_t* keycodes, size_t count, const wlr_keyboard_modifiers* modifiers) {
          if (grab == KeyboardGrab::Bypass) {
            wlr_seat_keyboard_enter(seat, target, keycodes, count, modifiers);
          } else {
            wlr_seat_keyboard_notify_enter(seat, target, keycodes, count, modifiers);
          }
        };

    wlr_keyboard* keyboard = wlr_seat_get_keyboard(seat);
    if (keyboard == nullptr) {
      enter(surface, nullptr, 0, nullptr);
      if (leavesXwayland) {
        m_xwayland->scheduleFocusClear();
      }
      return;
    }

    // The device's key array is physical state. Keys a bind consumed never
    // reached a client and their release never will, so handing them over as
    // held keys strands them: XWayland turns that into an endless key repeat.
    const std::unordered_set<uint32_t>* consumed = nullptr;
    for (const std::unique_ptr<Keyboard>& entry : m_keyboards) {
      if (entry->wlr() == keyboard) {
        consumed = &entry->consumedKeycodes();
        break;
      }
    }
    if (consumed == nullptr || consumed->empty()) {
      enter(surface, keyboard->keycodes, keyboard->num_keycodes, &keyboard->modifiers);
      if (leavesXwayland) {
        m_xwayland->scheduleFocusClear();
      }
      return;
    }
    std::array<uint32_t, WLR_KEYBOARD_KEYS_CAP> forwarded{};
    size_t count = 0;
    for (size_t i = 0; i < keyboard->num_keycodes; ++i) {
      if (!consumed->contains(keyboard->keycodes[i])) {
        forwarded[count++] = keyboard->keycodes[i];
      }
    }
    enter(surface, forwarded.data(), count, &keyboard->modifiers);
    if (leavesXwayland) {
      m_xwayland->scheduleFocusClear();
    }
  }

  void Server::forgetConsumedKeycodes() {
    for (const std::unique_ptr<Keyboard>& entry : m_keyboards) {
      entry->forgetConsumedKeycodes();
      if (m_globalShortcutService != nullptr) {
        m_globalShortcutService->removeKeyboard(reinterpret_cast<uintptr_t>(entry.get()));
      }
    }
  }

  void Server::notifyKeyboardClearFocus() {
    wlr_seat* seat = m_seat->wlr();
    // Remember what the outgoing surface was using, but leave the active layout
    // alone because no incoming surface has a layout to restore.
    if (inputSettings().keyboard.trackLayout == TrackLayout::Window) {
      if (const auto state = keyboardLayoutState(); state.has_value() && state->currentIndex < state->names.size()) {
        m_surfaceLayouts.remember(seat->keyboard_state.focused_surface, state->names[state->currentIndex]);
      }
    }
    wlr_seat_keyboard_notify_clear_focus(seat);
  }

  void Server::rememberKeyboardInputSource(Keyboard& keyboard) {
    if (m_inputMethodRelay == nullptr || !m_inputMethodRelay->ownsKeyboard(keyboard.wlr())) {
      m_keyboardInputSource = &keyboard;
    }
    if (!m_sessionState.stopping() && m_keyboardLeds != nullptr) {
      m_keyboardLeds->update(keyboard.wlr());
    }
  }

  Keyboard* Server::syntheticKeyboard() const {
    if (m_keyboardInputSource != nullptr) {
      return m_keyboardInputSource;
    }
    return m_keyboards.empty() ? nullptr : m_keyboards.front().get();
  }

  bool Server::syncingKeyboardLocks() const { return m_keyboardLeds != nullptr && m_keyboardLeds->syncing(); }

  void Server::refreshKeyboardLeds() {
    if (!m_sessionState.stopping() && m_keyboardLeds != nullptr) {
      m_keyboardLeds->update();
    }
  }

  void Server::removeKeyboard(Keyboard* keyboard) {
    if (m_inputCapture != nullptr) {
      m_inputCapture->removeKeyboard(keyboard->wlr());
    }
    if (m_globalShortcutService != nullptr) {
      m_globalShortcutService->removeKeyboard(reinterpret_cast<uintptr_t>(keyboard));
    }
    // A keyboard that leaves may take held keys with it.
    if (m_largeText != nullptr) {
      m_largeText->reset();
    }
    const bool physical = !keyboard->virtualDevice() && !AssistKeyboard::owns(keyboard->wlr());
    const auto source = reinterpret_cast<uintptr_t>(keyboard);
    const bool seatKeyboardRemoved = m_seat->keyboard() == keyboard->wlr();
    const bool sourceRemoved = m_keyboardLayoutSource == keyboard;
    const bool layoutKeyboardRemoved = !keyboard->virtualDevice();
    if (m_keyboardInputSource == keyboard) {
      m_keyboardInputSource = nullptr;
    }
    if (m_keyboardLeds != nullptr) {
      m_keyboardLeds->remove(keyboard->wlr());
    }
    std::erase_if(m_keyboards, [keyboard](const std::unique_ptr<Keyboard>& entry) { return entry.get() == keyboard; });
    if (seatKeyboardRemoved) {
      wlr_keyboard* replacement = m_keyboardInputSource != nullptr ? m_keyboardInputSource->wlr() : nullptr;
      if (replacement == nullptr) {
        for (const auto& entry : m_keyboards) {
          if (entry->wlr()->keymap != nullptr) {
            replacement = entry->wlr();
            break;
          }
        }
      }
      // Detach wlroots' later destroy listener so it cannot clear the replacement.
      m_seat->setKeyboard(replacement);
      // Publish the replacement keymap before its masks, or neutralize the
      // pointer-only client once the last keyboard is gone.
      m_seat->notifyPointerModifiers(replacement == nullptr);
    }
    if (sourceRemoved) {
      m_keyboardLayoutSource = nullptr;
      for (const auto& entry : m_keyboards) {
        if (!entry->virtualDevice()) {
          m_keyboardLayoutSource = entry.get();
          break;
        }
      }
    }
    // A fallback keyboard can provide the layout even when the canonical source is unusable.
    if (sourceRemoved || layoutKeyboardRemoved) {
      notifyKeyboardLayoutIpc();
    }
    updateSeatCapabilities();
    // Last: it can take the accessibility keyboard away, which comes back through here.
    if (physical && m_assistKeyboard != nullptr) {
      m_assistKeyboard->sourceRemoved(source);
    }
  }

} // namespace andromeda
