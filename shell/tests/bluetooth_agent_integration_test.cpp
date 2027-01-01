// The pairing agent against a BlueZ on the test bus: it registers again with a restarted BlueZ, drops the question of
// the one that left, and an answer that comes late never reaches the next question.
#include "dbus/bluetooth/bluetooth_agent.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <utility>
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
    int unregistrations = 0;
    bool refuses = false;
    // Device path -> "accepted" or the error name.
    std::map<std::string, std::string> answers;

    Bluez() {
      manager
          ->addVTable(
              sdbus::registerMethod("RegisterAgent")
                  .implementedAs([this](const sdbus::ObjectPath&, const std::string&) {
                    if (refuses) {
                      ++registrations;
                      throw sdbus::Error{sdbus::Error::Name{"org.bluez.Error.Failed"}, "refused"};
                    }
                    agentName = manager->getCurrentlyProcessedMessage().getSender();
                    ++registrations;
                  }),
              sdbus::registerMethod("RequestDefaultAgent")
                  .implementedAs([this](const sdbus::ObjectPath&) { ++defaults; }),
              sdbus::registerMethod("UnregisterAgent").implementedAs([this](const sdbus::ObjectPath&) {
                ++unregistrations;
              })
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

  // BlueZ's questions, the answers to current and past ones, and BlueZ restarts in random order.
  void randomOrder(
      SystemBus& bus, BluetoothAgent& agent, std::unique_ptr<Bluez>& bluez,
      const std::vector<BluetoothPairingRequest>& told
  ) {
    using Kind = BluetoothPairingKind;
    const std::array<std::string, 2> devices{"/org/bluez/hci0/dev_phone", "/org/bluez/hci0/dev_stranger"};
    constexpr auto kAgent = "org.bluez.Agent1";
    constexpr auto kRejected = "org.bluez.Error.Rejected";
    // Per call of BlueZ: empty while unanswered, else "accepted ..." or the error name.
    std::vector<std::string> replies;
    std::vector<std::string> expected;
    struct Question {
      Kind kind = Kind::None;
      std::string device;
      std::uint64_t id = 0;
      std::size_t call = 0;
      std::uint32_t passkey = 0;
    };
    Question asked;
    std::uint64_t lastId = 0;
    bool page = false;
    bool fresh = false;

    const auto pumpUntil = [&](const std::function<bool()>& ready) {
      const auto end = std::chrono::steady_clock::now() + 5s;
      while (!ready()) {
        TEST_CHECK(std::chrono::steady_clock::now() < end);
        bus.processPendingEvents();
        while (bluez->connection->processPendingEvent()) {
        }
        std::this_thread::sleep_for(20us);
      }
    };
    // Twice: the agent has then read all BlueZ sent, and BlueZ all the agent sent back.
    const auto roundTrip = [&] {
      for (int i = 0; i < 2; ++i) {
        bool pong = false;
        bluez->agentProxy()
            .callMethodAsync("Ping")
            .onInterface("org.freedesktop.DBus.Peer")
            .uponReplyInvoke([&pong](std::optional<sdbus::Error> error) {
              TEST_CHECK(!error.has_value());
              pong = true;
            });
        pumpUntil([&] { return pong; });
      }
    };

    const auto open = [&] {
      replies.emplace_back();
      expected.emplace_back();
      return replies.size() - 1;
    };
    const auto onVoid = [&replies](std::size_t call) {
      return [&replies, call](std::optional<sdbus::Error> error) {
        replies[call] = error.has_value() ? std::string{error->getName()} : std::string{"accepted"};
      };
    };
    const auto onPin = [&replies](std::size_t call) {
      return [&replies, call](std::optional<sdbus::Error> error, const std::string& pin) {
        replies[call] = error.has_value() ? std::string{error->getName()} : "accepted " + pin;
      };
    };
    const auto onPasskey = [&replies](std::size_t call) {
      return [&replies, call](std::optional<sdbus::Error> error, std::uint32_t passkey) {
        replies[call] = error.has_value() ? std::string{error->getName()} : "accepted " + std::to_string(passkey);
      };
    };

    const auto blocking = [&] { return asked.kind != Kind::None && asked.kind != Kind::DisplayPasskey; };
    const auto typed = [&] { return asked.kind == Kind::PinCode || asked.kind == Kind::Passkey; };
    const auto cancelled = [&] {
      if (blocking()) {
        expected[asked.call] = typed() ? "org.bluez.Error.Canceled" : kRejected;
      }
      asked = {};
    };
    const auto answered = [&](std::string reply) {
      expected[asked.call] = std::move(reply);
      asked = {};
    };
    // A question that holds a reply is refused while another one does.
    const auto question = [&](Kind kind, const std::string& device, std::size_t call, std::uint32_t passkey) {
      if (blocking()) {
        expected[call] = kRejected;
        return;
      }
      asked = {.kind = kind, .device = device, .call = call, .passkey = passkey};
      fresh = true;
    };
    const auto check = [&] {
      roundTrip();
      const BluetoothPairingRequest now = agent.pendingRequest();
      if (std::exchange(fresh, false)) {
        TEST_CHECK(now.id > lastId);
        lastId = asked.id = now.id;
      }
      TEST_CHECK(now.kind == asked.kind && now.id == asked.id && now.devicePath == asked.device);
      TEST_CHECK(asked.kind == Kind::None || (now.passkey == asked.passkey && now.heldByPage == page));
      TEST_CHECK(!told.empty() && told.back().id == now.id);
      TEST_CHECK(replies == expected);
    };

    for (std::uint32_t seed = 1; seed <= 6; ++seed) {
      std::mt19937 rng(seed);
      for (int step = 0; step < 200; ++step) {
        const std::string& device = devices[rng() % devices.size()];
        const sdbus::ObjectPath path{device};
        const auto number = static_cast<std::uint32_t>(rng() % 1000000);
        const std::array<std::uint64_t, 5> ids{asked.id, asked.id, lastId, lastId + 1, 0};
        const std::uint64_t id = ids[rng() % ids.size()];
        const bool current = asked.kind != Kind::None && id == asked.id;
        switch (rng() % 16) {
        case 0: {
          const auto call = open();
          bluez->agentProxy().callMethodAsync("RequestPinCode").onInterface(kAgent).withArguments(path)
              .uponReplyInvoke(onPin(call));
          question(Kind::PinCode, device, call, 0);
          break;
        }
        case 1: {
          const auto call = open();
          bluez->agentProxy().callMethodAsync("RequestPasskey").onInterface(kAgent).withArguments(path)
              .uponReplyInvoke(onPasskey(call));
          question(Kind::Passkey, device, call, 0);
          break;
        }
        case 2: {
          const auto call = open();
          switch (rng() % 4) {
          case 0:
            bluez->agentProxy().callMethodAsync("DisplayPinCode").onInterface(kAgent)
                .withArguments(path, std::string{"0000"}).uponReplyInvoke(onVoid(call));
            question(Kind::DisplayPinCode, device, call, 0);
            break;
          case 1:
            bluez->agentProxy().callMethodAsync("RequestConfirmation").onInterface(kAgent)
                .withArguments(path, number).uponReplyInvoke(onVoid(call));
            question(Kind::Confirm, device, call, number);
            break;
          case 2:
            bluez->agentProxy().callMethodAsync("RequestAuthorization").onInterface(kAgent).withArguments(path)
                .uponReplyInvoke(onVoid(call));
            question(Kind::Authorize, device, call, 0);
            break;
          default:
            bluez->agentProxy().callMethodAsync("AuthorizeService").onInterface(kAgent)
                .withArguments(path, std::string{"110b"}).uponReplyInvoke(onVoid(call));
            question(Kind::AuthorizeService, device, call, 0);
            break;
          }
          break;
        }
        case 3: {
          const auto call = open();
          bluez->agentProxy().callMethodAsync("DisplayPasskey").onInterface(kAgent)
              .withArguments(path, number, std::uint16_t{1}).uponReplyInvoke(onVoid(call));
          expected[call] = "accepted";
          if (asked.kind == Kind::DisplayPasskey && asked.device == device) {
            asked.passkey = number;
          } else if (!blocking()) {
            asked = {.kind = Kind::DisplayPasskey, .device = device, .call = call, .passkey = number};
            fresh = true;
          }
          break;
        }
        case 4:
          bluez->cancel();
          cancelled();
          break;
        case 5:
        case 6:
          // No screen says yes to a code that has to be typed.
          if (current && typed()) {
            break;
          }
          agent.acceptConfirm(id);
          if (current) {
            if (blocking()) {
              answered("accepted");
            } else {
              asked = {};
            }
          }
          break;
        case 7:
        case 8:
          agent.submitPin(id, "1234");
          if (current && asked.kind == Kind::PinCode) {
            answered("accepted 1234");
          }
          break;
        case 9:
        case 10:
          agent.submitPasskey(id, number);
          if (current && asked.kind == Kind::Passkey) {
            answered("accepted " + std::to_string(number));
          }
          break;
        case 11:
        case 12:
          agent.cancel(id);
          if (current) {
            cancelled();
          }
          break;
        case 13:
          page = (rng() & 1U) != 0;
          agent.setHeldByPage(page);
          break;
        case 14:
          if (rng() % 4 == 0) {
            auto left = std::move(bluez);
            left->connection->releaseName(sdbus::ServiceName{"org.bluez"});
            bluez = std::make_unique<Bluez>();
            cancelled();
            pumpUntil([&] { return bluez->registrations == 1 && bluez->defaults == 1; });
            roundTrip();
            // The one that left still gets the answer to its open question.
            while (left->connection->processPendingEvent()) {
            }
          }
          break;
        default:
          break;
        }
        check();
      }
      agent.cancel(asked.id);
      cancelled();
      check();
      TEST_CHECK(std::ranges::count(replies, std::string{}) == 0);
    }
    agent.setHeldByPage(false);
  }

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

  randomOrder(bus, agent, bluez, told);

  // An agent that BlueZ does not have ends without a call: on a computer without Bluetooth that call waits 25 s.
  {
    bluez.reset();
    pump([&] { return !agent.hasPendingRequest(); });
    bluez = std::make_unique<Bluez>();
    bluez->refuses = true;
    SystemBus otherBus;
    std::optional<BluetoothAgent> refused(std::in_place, otherBus);
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (bluez->registrations < 2 && std::chrono::steady_clock::now() < end) {
      bus.processPendingEvents();
      otherBus.processPendingEvents();
      while (bluez->connection->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(bluez->registrations == 2);
    for (int i = 0; i < 50; ++i) {
      otherBus.processPendingEvents();
      std::this_thread::sleep_for(1ms);
    }
    refused.reset(); // nobody answers here: a call would not come back
    for (int i = 0; i < 50; ++i) {
      while (bluez->connection->processPendingEvent()) {
      }
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(bluez->unregistrations == 0);
    bluez.reset();
    bluez = std::make_unique<Bluez>();
    pump([&] { return bluez->registrations == 1 && bluez->defaults == 1; });
    settle();
  }

  // The agent's destructor calls BlueZ and waits.
  bluez->connection->enterEventLoopAsync();
}
