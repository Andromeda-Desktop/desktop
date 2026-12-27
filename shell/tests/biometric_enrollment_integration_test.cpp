// A fingerprint enrollment ends when fprintd does, instead of waiting for a signal that nobody sends any more.
#include "auth/biometric_enrollment.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

namespace {

  const sdbus::ServiceName kFprintBusName{"net.reactivated.Fprint"};
  const sdbus::ObjectPath kManagerPath{"/net/reactivated/Fprint/Manager"};
  const sdbus::ObjectPath kDevicePath{"/net/reactivated/Fprint/Device/0"};
  constexpr auto kManagerInterface = "net.reactivated.Fprint.Manager";
  constexpr auto kDeviceInterface = "net.reactivated.Fprint.Device";

  // Answers every call; nothing starts it again once it left the test bus.
  class FakeFprintd {
  public:
    FakeFprintd()
        : m_connection(sdbus::createSessionBusConnection(kFprintBusName)),
          m_manager(sdbus::createObject(*m_connection, kManagerPath)),
          m_device(sdbus::createObject(*m_connection, kDevicePath)) {
      m_manager->addVTable(
                   sdbus::registerMethod("GetDefaultDevice").implementedAs([] { return kDevicePath; })
      ).forInterface(kManagerInterface);
      m_device
          ->addVTable(
              sdbus::registerMethod("ListEnrolledFingers").implementedAs([](const std::string& /*username*/) {
                return std::vector<std::string>{};
              }),
              sdbus::registerMethod("Claim").implementedAs([](const std::string& /*username*/) {}),
              sdbus::registerMethod("Release").implementedAs([this] { ++released; }),
              sdbus::registerMethod("EnrollStart").implementedAs([this](const std::string& /*finger*/) { ++started; }),
              sdbus::registerMethod("EnrollStop").implementedAs([] {}),
              sdbus::registerSignal("EnrollStatus").withParameters<std::string, bool>("result", "done")
          )
          .forInterface(kDeviceInterface);
      m_connection->enterEventLoopAsync();
    }
    ~FakeFprintd() { m_connection->leaveEventLoop(); }
    FakeFprintd(const FakeFprintd&) = delete;
    FakeFprintd& operator=(const FakeFprintd&) = delete;

    void leaveBus() { m_connection->releaseName(kFprintBusName); }

    std::atomic<int> started{0};
    std::atomic<int> released{0};

  private:
    std::unique_ptr<sdbus::IConnection> m_connection;
    std::unique_ptr<sdbus::IObject> m_manager;
    std::unique_ptr<sdbus::IObject> m_device;
  };

  void drainUntil(SystemBus& bus, const std::function<bool()>& ready) {
    for (int attempt = 0; attempt < 5000; ++attempt) {
      bus.processPendingEvents();
      if (ready()) {
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    noctalia::test::failCheck("timed out waiting for D-Bus state");
  }

  void serviceExitEndsTheEnrollment(bool stoppedBefore) {
    FakeFprintd fake;
    SystemBus bus;
    BiometricEnrollment enrollment(&bus, "someone");
    std::vector<bool> finished;
    enrollment.setFinishedCallback([&finished](BiometricEnrollment::Method method, bool ok) {
      TEST_CHECK(method == BiometricEnrollment::Method::Finger);
      finished.push_back(ok);
    });
    enrollment.probe();
    drainUntil(bus, [&] { return enrollment.fingerPresent(); });
    enrollment.start(BiometricEnrollment::Method::Finger);
    drainUntil(bus, [&] { return fake.started == 1; });
    if (stoppedBefore) {
      enrollment.stop();
      drainUntil(bus, [&] { return fake.released == 1; });
    }

    fake.leaveBus();
    if (!stoppedBefore) {
      drainUntil(bus, [&] { return !finished.empty(); });
    }
    // The next probe finds no fprintd, so the signal that it left has been read as well.
    enrollment.probe();
    drainUntil(bus, [&] { return !enrollment.fingerPresent(); });
    TEST_CHECK(enrollment.enrolling() == BiometricEnrollment::Method::None);
    TEST_CHECK(finished == (stoppedBefore ? std::vector<bool>{} : std::vector<bool>{false}));
  }

} // namespace

int main() {
  serviceExitEndsTheEnrollment(false);
  serviceExitEndsTheEnrollment(true);
  return 0;
}
