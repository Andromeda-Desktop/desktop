#include "system/system_monitor_service.h"

#include <atomic>
#include <chrono>
#include <dlfcn.h>
#include <print>
#include <thread>

namespace {

  constexpr int kSkipped = 77;

  template <typename Condition> bool reached(std::chrono::milliseconds limit, Condition condition) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!condition()) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
  }

  int fail(const char* message) {
    std::println(stderr, "system_monitor_sleep_test: FAIL: {}", message);
    return 1;
  }

} // namespace

int main() {
  using std::chrono::milliseconds;
  void* nvml = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
  auto* calls = nvml != nullptr ? static_cast<std::atomic<int>*>(dlsym(nvml, "fakeNvmlCalls")) : nullptr;
  auto* sessions = nvml != nullptr ? static_cast<std::atomic<int>*>(dlsym(nvml, "fakeNvmlOpenSessions")) : nullptr;
  if (calls == nullptr || sessions == nullptr) {
    return fail("the fake libnvidia-ml.so.1 is not the one that loads");
  }

  SystemMonitorService monitor;
  monitor.retainGpuTemp();
  monitor.retainSampling();
  if (!reached(milliseconds(3000), [&] { return sessions->load() == 1; })) {
    std::println(stderr, "system_monitor_sleep_test: SKIP: this machine's GPU is read without NVML");
    return kSkipped;
  }

  monitor.setDriversAwake(false);
  if (!reached(milliseconds(1000), [&] { return sessions->load() == 0; })) {
    return fail("the driver session stays open while the drivers sleep");
  }
  const int before = calls->load();
  const auto sampledAt = monitor.latest().sampledAt;
  // A widget that appears after a wake that a driver holds up asks for samples too.
  monitor.retainGpuUsage();
  monitor.retainSampling();
  if (!reached(milliseconds(5000), [&] { return monitor.latest().sampledAt != sampledAt; })) {
    return fail("the processor and memory samples stop while a driver sleeps");
  }
  if (calls->load() != before) {
    return fail("the driver is called while it sleeps");
  }

  monitor.setDriversAwake(true);
  if (!reached(milliseconds(5000), [&] { return sessions->load() == 1; })) {
    return fail("sampling does not come back after the sleep");
  }
  return 0;
}
