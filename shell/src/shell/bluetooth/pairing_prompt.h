#pragma once

#include "dbus/bluetooth/bluetooth_agent.h"
#include "dbus/bluetooth/bluetooth_uuid_names.h"
#include "i18n/i18n.h"
#include "util/parse_number.h"
#include "util/string_utils.h"

#include <cstdint>
#include <format>
#include <string>

// One pairing question as words and answers, for the panel and Settings.
namespace pairing_prompt {

  [[nodiscard]] inline bool needsInput(BluetoothPairingKind kind) {
    return kind == BluetoothPairingKind::PinCode || kind == BluetoothPairingKind::Passkey;
  }

  // A "Pair" answer is enough.
  [[nodiscard]] inline bool isYesNo(BluetoothPairingKind kind) {
    return kind == BluetoothPairingKind::Confirm || kind == BluetoothPairingKind::Authorize
        || kind == BluetoothPairingKind::AuthorizeService || kind == BluetoothPairingKind::DisplayPinCode;
  }

  // The code to compare or to type on the device; empty when the question shows none.
  [[nodiscard]] inline std::string shownCode(const BluetoothPairingRequest& request) {
    if (request.kind == BluetoothPairingKind::DisplayPinCode) {
      return request.pin;
    }
    if (request.kind == BluetoothPairingKind::Confirm || request.kind == BluetoothPairingKind::DisplayPasskey) {
      return std::format("{:06}", request.passkey);
    }
    return {};
  }

  [[nodiscard]] inline std::string detail(const BluetoothPairingRequest& request) {
    const auto say = [](const char* key) {
      return i18n::tr(std::string("control-center.bluetooth.pairing-detail.") + key);
    };
    switch (request.kind) {
    case BluetoothPairingKind::Confirm:
      return say("confirm");
    case BluetoothPairingKind::Authorize:
      return say("authorize");
    case BluetoothPairingKind::AuthorizeService:
      return i18n::tr(
          "control-center.bluetooth.pairing-detail.authorize-service", "uuid", bluetoothServiceLabel(request.uuid)
      );
    case BluetoothPairingKind::DisplayPinCode:
      return say("display-pin");
    case BluetoothPairingKind::DisplayPasskey:
      return say("display-passkey");
    case BluetoothPairingKind::PinCode:
      return say("pin-code");
    case BluetoothPairingKind::Passkey:
      return say("passkey");
    case BluetoothPairingKind::None:
      break;
    }
    return {};
  }

  // Sends a typed PIN or passkey; a passkey that is no number ends the pairing.
  inline void submit(BluetoothAgent& agent, BluetoothPairingKind kind, std::uint64_t id, const std::string& value) {
    if (kind == BluetoothPairingKind::PinCode) {
      agent.submitPin(id, value);
    } else if (const auto passkey = parseNumber<std::uint32_t>(StringUtils::trim(value));
               passkey.has_value() && *passkey <= 999999) {
      agent.submitPasskey(id, *passkey);
    } else {
      agent.cancel(id);
    }
  }

} // namespace pairing_prompt
