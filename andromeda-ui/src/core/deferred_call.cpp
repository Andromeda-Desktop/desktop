#include "core/deferred_call.h"
#include "core/sys/sys.h"
#include "protocols/async_file_writer.h"

#include <mutex>
#include <unordered_map>

namespace {

  // Every process that runs DeferredCall gets file-write completions on its main loop.
  [[maybe_unused]] const bool kFileWriteDonePoster =
      (andromeda::setFileWriteDonePoster([](std::function<void()> fn) { DeferredCall::callLater(std::move(fn)); }), true);

  // Never destroyed: worker threads may post while static destructors run at exit.
  std::mutex& deferredMutex() {
    static auto* mutex = new std::mutex;
    return *mutex;
  }

  // Guarded by deferredMutex(). By the address of the file's name, a constant of the program.
  std::unordered_map<const char*, std::uint64_t>& callsByFile() {
    static auto* calls = new std::unordered_map<const char*, std::uint64_t>;
    return *calls;
  }

  const sys::WakeFd& wake() {
    static const auto* wake = new sys::WakeFd;
    return *wake;
  }

} // namespace

std::vector<std::function<void()>>& DeferredCall::queue() {
  static auto* q = new std::vector<std::function<void()>>;
  return *q;
}

void DeferredCall::callLater(std::function<void()> fn, std::source_location where) {
  {
    std::scoped_lock lock(deferredMutex());
    queue().push_back(std::move(fn));
    ++callsByFile()[where.file_name()];
  }
  (void)wake().signal();
}

std::vector<DeferredCall::Use> DeferredCall::uses() {
  std::scoped_lock lock(deferredMutex());
  std::vector<Use> uses;
  for (const auto& [file, calls] : callsByFile()) {
    uses.push_back({file, calls});
  }
  return uses;
}

std::vector<std::function<void()>> DeferredCall::takePending() {
  std::scoped_lock lock(deferredMutex());
  auto pending = std::move(queue());
  queue().clear();
  return pending;
}

void DeferredCall::drainWakeFd() { wake().drain(); }

int DeferredCall::wakeFd() { return wake().pollFd(); }
