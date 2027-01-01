#include "dbus/bluetooth/bluetooth_agent.h"

#include "core/log.h"
#include "dbus/name_owner_watch.h"
#include "dbus/system_bus.h"

#include <optional>
#include <sdbus-c++/IConnection.h>
#include <sdbus-c++/IObject.h>
#include <sdbus-c++/MethodResult.h>
#include <sdbus-c++/Types.h>
#include <sdbus-c++/VTableItems.h>
#include <utility>

namespace {

  constexpr Logger kLog("bluetooth");

  const sdbus::ServiceName kBluezBusName{"org.bluez"};
  const sdbus::ObjectPath kBluezRoot{"/org/bluez"};
  const sdbus::ObjectPath kAgentObjectPath{"/org/andromeda/BluetoothAgent"};
  constexpr auto kAgentInterface = "org.bluez.Agent1";
  constexpr auto kAgentManagerInterface = "org.bluez.AgentManager1";
  constexpr auto kCapability = "KeyboardDisplay";

  const sdbus::Error::Name kErrRejected{"org.bluez.Error.Rejected"};
  const sdbus::Error::Name kErrCanceled{"org.bluez.Error.Canceled"};

} // namespace

struct BluetoothAgent::Impl {
  SystemBus& bus;
  std::unique_ptr<sdbus::IObject> object;
  // Owns the pending registration calls: destroying it cancels their replies.
  std::unique_ptr<sdbus::IProxy> agentManager;
  NameOwnerWatch ownerWatch;
  BluetoothAgent::RequestCallback requestCallback;

  std::uint64_t lastId = 0;
  bool registered = false; // with the BlueZ that runs now
  bool pageHolds = false;
  BluetoothPairingRequest pending;
  std::optional<sdbus::Result<std::string>> pendingString;
  std::optional<sdbus::Result<std::uint32_t>> pendingUint;
  std::optional<sdbus::Result<>> pendingVoid;

  explicit Impl(SystemBus& b) : bus(b) {}

  [[nodiscard]] bool hasPending() const noexcept { return pending.kind != BluetoothPairingKind::None; }
  // A request that holds a reply blocks the next one; a passkey display holds none, so a new request replaces it.
  [[nodiscard]] bool blocking() const noexcept { return pendingString || pendingUint || pendingVoid; }

  void rejectIfBusy(auto& result, const char* what) {
    kLog.debug("{} while another request pending -> rejected", what);
    result.returnError(sdbus::Error{kErrRejected, "another pairing request is already pending"});
  }

  void clearPending() {
    pending = BluetoothPairingRequest{};
    pendingString.reset();
    pendingUint.reset();
    pendingVoid.reset();
  }

  // Replaces a display that holds no reply; every other request was refused before.
  void begin(BluetoothPairingKind kind, std::string device) {
    clearPending();
    pending.id = ++lastId;
    pending.heldByPage = pageHolds;
    pending.kind = kind;
    pending.devicePath = std::move(device);
  }

  void end() {
    clearPending();
    if (requestCallback) {
      requestCallback(pending);
    }
  }

  void fireCallback() {
    if (requestCallback) {
      requestCallback(pending);
    } else {
      kLog.debug("pairing request with no UI handler -> rejecting");
      cancelPending();
    }
  }

  void cancelPending() {
    if (pendingString) {
      pendingString->returnError(sdbus::Error{kErrCanceled, "user canceled"});
    }
    if (pendingUint) {
      pendingUint->returnError(sdbus::Error{kErrCanceled, "user canceled"});
    }
    if (pendingVoid) {
      pendingVoid->returnError(sdbus::Error{kErrRejected, "user canceled"});
    }
    end();
  }

  void onRequestPinCode(sdbus::Result<std::string>&& result, sdbus::ObjectPath device) {
    if (blocking()) {
      rejectIfBusy(result, "RequestPinCode");
      return;
    }
    begin(BluetoothPairingKind::PinCode, std::move(device));
    pendingString = std::move(result);
    fireCallback();
  }

  void onDisplayPinCode(sdbus::Result<>&& result, sdbus::ObjectPath device, std::string pincode) {
    if (blocking()) {
      rejectIfBusy(result, "DisplayPinCode");
      return;
    }
    begin(BluetoothPairingKind::DisplayPinCode, std::move(device));
    pending.pin = std::move(pincode);
    pendingVoid = std::move(result);
    fireCallback();
  }

  void onRequestPasskey(sdbus::Result<std::uint32_t>&& result, sdbus::ObjectPath device) {
    if (blocking()) {
      rejectIfBusy(result, "RequestPasskey");
      return;
    }
    begin(BluetoothPairingKind::Passkey, std::move(device));
    pendingUint = std::move(result);
    fireCallback();
  }

  void onDisplayPasskey(const sdbus::ObjectPath& device, std::uint32_t passkey, std::uint16_t entered) {
    // DisplayPasskey is fire-and-forget per the Agent1 spec. Show it, replace
    // any pending display state, but do not hold a reply context.
    if (pending.kind == BluetoothPairingKind::DisplayPasskey && pending.devicePath == std::string(device)) {
      pending.passkey = passkey;
      pending.entered = entered;
      if (requestCallback) {
        requestCallback(pending);
      }
      return;
    }
    if (blocking()) {
      return;
    }
    begin(BluetoothPairingKind::DisplayPasskey, device);
    pending.passkey = passkey;
    pending.entered = entered;
    if (requestCallback) {
      requestCallback(pending);
    }
  }

  void onRequestConfirmation(sdbus::Result<>&& result, sdbus::ObjectPath device, std::uint32_t passkey) {
    if (blocking()) {
      rejectIfBusy(result, "RequestConfirmation");
      return;
    }
    begin(BluetoothPairingKind::Confirm, std::move(device));
    pending.passkey = passkey;
    pendingVoid = std::move(result);
    fireCallback();
  }

  void onRequestAuthorization(sdbus::Result<>&& result, sdbus::ObjectPath device) {
    if (blocking()) {
      rejectIfBusy(result, "RequestAuthorization");
      return;
    }
    begin(BluetoothPairingKind::Authorize, std::move(device));
    pendingVoid = std::move(result);
    fireCallback();
  }

  void onAuthorizeService(sdbus::Result<>&& result, sdbus::ObjectPath device, std::string uuid) {
    if (blocking()) {
      rejectIfBusy(result, "AuthorizeService");
      return;
    }
    begin(BluetoothPairingKind::AuthorizeService, std::move(device));
    pending.uuid = std::move(uuid);
    pendingVoid = std::move(result);
    fireCallback();
  }

  void onCancel() {
    if (!hasPending()) {
      return;
    }
    kLog.debug("BlueZ canceled pending pairing");
    cancelPending();
  }

  void registerWithBluez() {
    agentManager->callMethodAsync("RegisterAgent")
        .onInterface(kAgentManagerInterface)
        .withArguments(kAgentObjectPath, std::string(kCapability))
        .uponReplyInvoke([this](std::optional<sdbus::Error> error) {
          if (error.has_value()) {
            kLog.warn("BlueZ agent registration failed: {}", error->getMessage());
            return;
          }
          registered = true;
          agentManager->callMethodAsync("RequestDefaultAgent")
              .onInterface(kAgentManagerInterface)
              .withArguments(kAgentObjectPath)
              .uponReplyInvoke([](std::optional<sdbus::Error> defaultError) {
                if (defaultError.has_value()) {
                  kLog.warn("BlueZ default agent request failed: {}", defaultError->getMessage());
                  return;
                }
                kLog.info("registered BlueZ agent at {}", std::string(kAgentObjectPath));
              });
        });
  }

  // BlueZ keeps its agents in memory: a restarted one knows none and waits for no answer.
  void onOwnerChanged(const std::string& oldOwner, const std::string& newOwner) {
    if (!oldOwner.empty() && hasPending()) {
      cancelPending();
    }
    registered = false;
    if (newOwner.empty()) {
      return;
    }
    try {
      registerWithBluez();
    } catch (const sdbus::Error& e) {
      kLog.warn("BlueZ agent registration failed: {}", e.what());
    }
  }
};

BluetoothAgent::BluetoothAgent(SystemBus& bus) : m_impl(std::make_unique<Impl>(bus)) {
  m_impl->object = sdbus::createObject(bus.connection(), kAgentObjectPath);

  m_impl->object
      ->addVTable(
          sdbus::registerMethod("Release").implementedAs([] {}),
          sdbus::registerMethod("RequestPinCode")
              .withInputParamNames("device")
              .withOutputParamNames("pincode")
              .implementedAs([this](sdbus::Result<std::string>&& result, sdbus::ObjectPath device) {
                m_impl->onRequestPinCode(std::move(result), std::move(device));
              }),
          sdbus::registerMethod("DisplayPinCode")
              .withInputParamNames("device", "pincode")
              .implementedAs([this](sdbus::Result<>&& result, sdbus::ObjectPath device, std::string pincode) {
                m_impl->onDisplayPinCode(std::move(result), std::move(device), std::move(pincode));
              }),
          sdbus::registerMethod("RequestPasskey")
              .withInputParamNames("device")
              .withOutputParamNames("passkey")
              .implementedAs([this](sdbus::Result<std::uint32_t>&& result, sdbus::ObjectPath device) {
                m_impl->onRequestPasskey(std::move(result), std::move(device));
              }),
          sdbus::registerMethod("DisplayPasskey")
              .withInputParamNames("device", "passkey", "entered")
              .implementedAs([this](const sdbus::ObjectPath& device, std::uint32_t passkey, std::uint16_t entered) {
                m_impl->onDisplayPasskey(device, passkey, entered);
              }),
          sdbus::registerMethod("RequestConfirmation")
              .withInputParamNames("device", "passkey")
              .implementedAs([this](sdbus::Result<>&& result, sdbus::ObjectPath device, std::uint32_t passkey) {
                m_impl->onRequestConfirmation(std::move(result), std::move(device), passkey);
              }),
          sdbus::registerMethod("RequestAuthorization")
              .withInputParamNames("device")
              .implementedAs([this](sdbus::Result<>&& result, sdbus::ObjectPath device) {
                m_impl->onRequestAuthorization(std::move(result), std::move(device));
              }),
          sdbus::registerMethod("AuthorizeService")
              .withInputParamNames("device", "uuid")
              .implementedAs([this](sdbus::Result<>&& result, sdbus::ObjectPath device, std::string uuid) {
                m_impl->onAuthorizeService(std::move(result), std::move(device), std::move(uuid));
              }),
          sdbus::registerMethod("Cancel").implementedAs([this] { m_impl->onCancel(); })
      )
      .forInterface(kAgentInterface);

  try {
    m_impl->agentManager = sdbus::createProxy(bus.connection(), kBluezBusName, kBluezRoot);
    m_impl->ownerWatch = NameOwnerWatch::name(
        bus.connection(), kBluezBusName,
        [impl = m_impl.get()](const std::string& /*name*/, const std::string& oldOwner, const std::string& newOwner) {
          impl->onOwnerChanged(oldOwner, newOwner);
        }
    );
  } catch (const sdbus::Error& e) {
    kLog.warn("BlueZ agent registration failed: {}", e.what());
  }
}

BluetoothAgent::~BluetoothAgent() {
  if (m_impl == nullptr) {
    return;
  }
  m_impl->requestCallback = {};
  m_impl->cancelPending();
  // Without a Bluetooth adapter systemd skips bluetoothd, and D-Bus lets a call to it wait for 25 s: log out hung.
  if (!m_impl->registered) {
    return;
  }
  try {
    auto agentManager = sdbus::createProxy(m_impl->bus.connection(), kBluezBusName, kBluezRoot);
    agentManager->callMethod("UnregisterAgent").onInterface(kAgentManagerInterface).withArguments(kAgentObjectPath);
  } catch (const sdbus::Error& e) {
    kLog.debug("BlueZ agent unregister failed: {}", e.what());
  }
}

void BluetoothAgent::setRequestCallback(RequestCallback callback) {
  if (m_impl != nullptr) {
    m_impl->requestCallback = std::move(callback);
  }
}

void BluetoothAgent::setHeldByPage(bool held) {
  if (m_impl == nullptr || m_impl->pageHolds == held) {
    return;
  }
  m_impl->pageHolds = held;
  if (m_impl->hasPending()) {
    m_impl->pending.heldByPage = held;
    if (m_impl->requestCallback) {
      m_impl->requestCallback(m_impl->pending);
    }
  }
}

void BluetoothAgent::acceptConfirm(std::uint64_t id) {
  if (m_impl->pending.id != id || !m_impl->hasPending()) {
    return;
  }
  if (m_impl->pendingVoid) {
    m_impl->pendingVoid->returnResults();
  }
  m_impl->end();
}

void BluetoothAgent::submitPin(std::uint64_t id, const std::string& pin) {
  if (m_impl->pending.id != id || !m_impl->pendingString) {
    return;
  }
  m_impl->pendingString->returnResults(pin);
  m_impl->end();
}

void BluetoothAgent::submitPasskey(std::uint64_t id, std::uint32_t passkey) {
  if (m_impl->pending.id != id || !m_impl->pendingUint) {
    return;
  }
  m_impl->pendingUint->returnResults(passkey);
  m_impl->end();
}

void BluetoothAgent::cancel(std::uint64_t id) {
  if (m_impl->pending.id == id && m_impl->hasPending()) {
    m_impl->cancelPending();
  }
}

bool BluetoothAgent::hasPendingRequest() const noexcept { return m_impl != nullptr && m_impl->hasPending(); }

BluetoothPairingRequest BluetoothAgent::pendingRequest() const {
  return m_impl != nullptr ? m_impl->pending : BluetoothPairingRequest{};
}
