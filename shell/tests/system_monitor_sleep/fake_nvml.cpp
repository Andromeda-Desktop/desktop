// Stands in for libnvidia-ml.so.1: one GPU, and counters of the driver calls and of the open sessions.
#include <atomic>

extern "C" {

std::atomic<int> fakeNvmlCalls{0};
std::atomic<int> fakeNvmlOpenSessions{0};

int nvmlInit_v2() {
  ++fakeNvmlCalls;
  ++fakeNvmlOpenSessions;
  return 0;
}

int nvmlShutdown() {
  ++fakeNvmlCalls;
  --fakeNvmlOpenSessions;
  return 0;
}

int nvmlDeviceGetCount_v2(unsigned int* count) {
  ++fakeNvmlCalls;
  *count = 1;
  return 0;
}

int nvmlDeviceGetHandleByIndex_v2(unsigned int /*index*/, void** device) {
  ++fakeNvmlCalls;
  *device = &fakeNvmlCalls;
  return 0;
}

int nvmlDeviceGetTemperature(void* /*device*/, unsigned int /*sensor*/, unsigned int* celsius) {
  ++fakeNvmlCalls;
  *celsius = 45;
  return 0;
}

int nvmlDeviceGetUtilizationRates(void* /*device*/, unsigned int* gpuAndMemory) {
  ++fakeNvmlCalls;
  gpuAndMemory[0] = 5;
  gpuAndMemory[1] = 5;
  return 0;
}

int nvmlDeviceGetMemoryInfo(void* /*device*/, unsigned long long* totalFreeUsed) {
  ++fakeNvmlCalls;
  totalFreeUsed[0] = 4096;
  totalFreeUsed[1] = 2048;
  totalFreeUsed[2] = 2048;
  return 0;
}

} // extern "C"
