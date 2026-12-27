// The pairing agent against a BlueZ on the test bus: it registers again with a restarted BlueZ, drops the question of
// the one that left, and an answer that comes late never reaches the next question.
#include "dbus/bluetooth/bluetooth_agent.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {

  // One run of bluetoothd: a connection of its own, so its unique name ends with it.
  struct Bluez {
    std::unique_ptr<sdbus::IConnection> connection =
        sdbus::createSessionBusConnection(sdbus::ServiceName{"org.bluez"});
    std::unique_ptr<sdbus::IObject> manager = sdbus::createObject(*connection, sdbus::ObjectPath{"/org/bluez"});
    std::unique_ptr<sdbus::IProxy> agent;
    std::string agentName;
    int registrations = 0;
    int defaults = 0;
    // Device path -> "accepted" or the error name.
    std::map<std::string, std::string> answers;

    Bluez() {
      manager
          ->addVTable(
              sdbus::registerMethod("RegisterAgent")
                  .implementedAs([this](const sdbus::ObjectPath&, const std::string&) {
                    agentName = manager->getCurrentlyProcessedMessage().getSender();
                    ++registrations;
                  }),
              sdbus::registerMethod("RequestDefaultAgent")
                  .implementedAs([this](const sdbus::ObjectPath&) { ++defaults; }),
              sdbus::registerMethod("UnregisterAgent").implementedAs([](const sdbus::ObjectPath&) {})
          )
          .forInterface("org.bluez.AgentManager1");
    }

    sdbus::IProxy& agentProxy() {
      if (agent == nullptr) {
        agent = sdbus::createProxy(
            *connection, sdbus::ServiceName{agentName}, sdbus::ObjectPath{"/org/andromeda/BluetoothAgent"}
        );
      }
      return *agent;
    }

    std::function<void(std::optional<sdbus::Error>)> note(const std::string& device) {
      return [this, device](std::optional<sdbus::Error> error) {
        answers[device] = error.has_value() ? std::string{error->getName()} : "accepted";
      };
    }

    void confirm(const std::string& device, std::uint32_t passkey) {
      agentProxy()
          .callMethodAsync("RequestConfirmation")
          .onInterface("org.bluez.Agent1")
          .withArguments(sdbus::ObjectPath{device}, passkey)
          .uponReplyInvoke(note(device));
    }
    void authorize(const std::string& device) {
      agentProxy()
          .callMethodAsync("RequestAuthorization")
          .onInterface("org.bluez.Agent1")
          .withArguments(sdbus::ObjectPath{device})
          .uponReplyInvoke(note(device));
    }
    void cancel() {
      agentProxy()
          .callMethodAsync("Cancel")
          .onInterface("org.bluez.Agent1")
          .uponReplyInvoke([](std::optional<sdbus::Error>) {});
    }
  };

} // namespace

int main() {
  auto bluez = std::make_unique<Bluez>();
  SystemBus bus;
  const auto pumpFor = [&](std::chrono::milliseconds limit, const std::function<bool()>& ready) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!ready() && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      while (bluez != nullptr && bluez->connection->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    return ready();
  };
  const auto pump = [&](const std::function<bool()>& ready) { TEST_CHECK(pumpFor(5s, ready)); };
  const auto settle = [&] { (void)pumpFor(50ms, [] { return false; }); };

  BluetoothAgent agent(bus);
  std::vector<BluetoothPairingRequest> told;
  agent.setRequestCallback([&told](const BluetoothPairingRequest& request) { told.push_back(request); });
  pump([&] { return bluez->registrations == 1 && bluez->defaults == 1; });

  const std::string phone = "/org/bluez/hci0/dev_phone";
  const std::string stranger = "/org/bluez/hci0/dev_stranger";
  const auto asks = [&](const std::string& device) {
    return [&agent, device] { return agent.pendingRequest().devicePath == device; };
  };

  // The phone's question ends, and a stranger's comes: the yes that was meant for the phone reaches nobody.
  bluez->confirm(phone, 123456);
  pump(asks(phone));
  const std::uint64_t phoneRequest = agent.pendingRequest().id;
  bluez->cancel();
  pump([&] { return bluez->answers.contains(phone); });
  TEST_CHECK(!agent.hasPendingRequest() && told.back().kind == BluetoothPairingKind::None);
  bluez->authorize(stranger);
  pump(asks(stranger));
  TEST_CHECK(agent.pendingRequest().id != phoneRequest);
  agent.acceptConfirm(phoneRequest);
  agent.cancel(phoneRequest);
  agent.acceptConfirm(0);
  settle();
  TEST_CHECK(asks(stranger)() && !bluez->answers.contains(stranger));
  // Its own answer does.
  agent.acceptConfirm(agent.pendingRequest().id);
  pump([&] { return bluez->answers.contains(stranger); });
  TEST_CHECK(bluez->answers.at(stranger) == "accepted" && !agent.hasPendingRequest());

  // BlueZ restarts with a question open: that question ends, and the new BlueZ gets the agent and can ask.
  bluez->confirm(phone, 654321);
  pump(asks(phone));
  bluez.reset();
  pump([&] { return !agent.hasPendingRequest(); });
  TEST_CHECK(told.back().kind == BluetoothPairingKind::None);
  bluez = std::make_unique<Bluez>();
  pump([&] { return bluez->registrations == 1 && bluez->defaults == 1; });
  bluez->confirm(phone, 111111);
  pump(asks(phone));
  agent.acceptConfirm(agent.pendingRequest().id);
  pump([&] { return bluez->answers.contains(phone); });
  TEST_CHECK(bluez->answers.at(phone) == "accepted");

  // The agent's destructor calls BlueZ and waits.
  bluez->connection->enterEventLoopAsync();
}
