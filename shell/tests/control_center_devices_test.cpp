#include "dbus/power/profile_request.h"
#include "shell/control_center/battery_reading.h"
#include "shell/control_center/sheet/quick_footer_layout.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <limits>

namespace {

  void checkReadings() {
    using namespace control_center;
    UPowerState state{.percentage = 67.9, .energyRate = 27.4, .state = BatteryState::Charging,
                      .timeToEmpty = 7000, .timeToFull = 2640};
    const auto absent = batteryReading(state, false);
    TEST_CHECK(!absent.percent && !absent.seconds && !absent.watts);
    state.isPresent = true;
    auto value = batteryReading(state, false);
    TEST_CHECK(value.percent == 68 && value.seconds == 2640 && value.watts == 27.4);

    UPowerDeviceInfo device;
    device.chargeLimit.configuredEnd = 80;
    TEST_CHECK(!chargeCapped(&device));
    device.chargeLimit.enabled = true;
    TEST_CHECK(chargeCapped(&device));
    TEST_CHECK(!batteryReading(state, chargeCapped(&device)).seconds);
    device.chargeLimit.effectiveEnd = 100;
    TEST_CHECK(!chargeCapped(&device));
    device.chargeLimit.enabled = false;
    device.chargeLimit.effectiveEnd = 80;
    TEST_CHECK(chargeCapped(&device));

    state.state = BatteryState::Discharging;
    TEST_CHECK(batteryReading(state, true).seconds == 7000);
    for (const auto status : {BatteryState::FullyCharged, BatteryState::Empty, BatteryState::PendingCharge,
                              BatteryState::PendingDischarge, BatteryState::Unknown}) {
      state.state = status;
      value = batteryReading(state, false);
      TEST_CHECK(value.percent == 68 && !value.seconds && !value.watts);
    }
    state.state = BatteryState::Charging;
    state.timeToFull = 0;
    state.energyRate = 0;
    state.percentage = 0;
    value = batteryReading(state, false);
    TEST_CHECK(value.percent == 0 && !value.watts && !value.seconds);
    state.energyRate = std::numeric_limits<double>::infinity();
    state.percentage = std::numeric_limits<double>::quiet_NaN();
    value = batteryReading(state, false);
    TEST_CHECK(!value.percent && !value.watts);
  }

  void checkConfirmation() {
    ProfileRequest request;
    TEST_CHECK(request.read(request.readTicket(), "balanced"));
    auto stale = request.readTicket();
    const auto first = request.begin("performance");
    TEST_CHECK(!request.read(stale, "power-saver"));
    TEST_CHECK(request.confirmed() == "balanced" && request.pending() == "performance");
    const auto during = request.readTicket();
    TEST_CHECK(!request.read(during, "performance"));
    const auto second = request.begin("power-saver");
    TEST_CHECK(!request.current(first) && request.current(second));
    const auto beforeReply = request.readTicket();
    request.accepted();
    TEST_CHECK(!request.read(beforeReply, "performance"));
    TEST_CHECK(request.needsRead(request.readTicket()));
    TEST_CHECK(request.read(request.readTicket(), "power-saver"));
    TEST_CHECK(request.pending().empty() && request.confirmed() == "power-saver");
    TEST_CHECK(request.failed().empty());

    (void)request.begin("performance");
    request.accepted();
    TEST_CHECK(request.read(request.readTicket(), "power-saver"));
    TEST_CHECK(request.failed() == "performance" && request.pending().empty());
    const auto retry = request.begin("performance");
    TEST_CHECK(request.failed().empty());
    request.fail();
    TEST_CHECK(!request.current(retry) && request.failed() == "performance");
    TEST_CHECK(request.confirmed() == "power-saver");
    (void)request.begin("performance");
    request.accepted();
    TEST_CHECK(request.read(request.readTicket(), "performance"));
    TEST_CHECK(request.failed().empty() && request.pending().empty());
    TEST_CHECK(request.read(request.readTicket(), "balanced"));
  }

  void checkQuickFooter() {
    for (const float scale : {1.0F, 1.25F, 1.5F, 2.0F}) {
      const auto plan = [scale](float available, bool hasStatus = true) {
        return quickFooterLayout(available * scale, 40 * scale, 8 * scale, 4, 96 * scale, hasStatus);
      };
      // Four actions take 184 units; status needs another 8-unit gap and 96 units.
      TEST_CHECK(!plan(336).wrapActions && plan(336).showStatus);
      TEST_CHECK(plan(288).showStatus && !plan(287).showStatus);
      TEST_CHECK(!plan(336, false).showStatus);
      TEST_CHECK(!plan(184).wrapActions && !plan(184).showStatus);
      TEST_CHECK(plan(183).wrapActions && plan(183).actionWidth == 40 * scale);
      TEST_CHECK(plan(32).wrapActions && plan(32).actionWidth == 32 * scale);
    }
  }

} // namespace

TEST_MAIN(control_center_devices) {
  checkReadings();
  checkConfirmation();
  checkQuickFooter();
  return 0;
}
