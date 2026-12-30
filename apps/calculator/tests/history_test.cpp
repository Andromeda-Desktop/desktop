#include "calculator_history.h"
#include "protocols/async_file_writer.h"
#include "core/deferred_call.h"

#include <cassert>
#include <chrono>
#include <poll.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>

namespace {
  bool runDeferredUntil(auto done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      pollfd wake{.fd = DeferredCall::wakeFd(), .events = POLLIN};
      if (remaining.count() <= 0 || poll(&wake, 1, static_cast<int>(remaining.count())) != 1) {
        return false;
      }
      DeferredCall::drainWakeFd();
      for (auto& fn : DeferredCall::takePending()) {
        fn();
      }
    }
    return true;
  }
}

int main() {
  namespace fs = std::filesystem;
  const auto state = fs::temp_directory_path() / ("andromeda-calculator-history-" + std::to_string(getpid()));
  const auto file = state / "history.json";
  fs::create_directories(state);

  auto barrier = [] {
    bool done = false;
    andromeda::runFileOpAsync([] { return true; }, [&done](bool ok) { done = ok; });
    assert(runDeferredUntil([&done] { return done; }));
  };

  {
    CalculatorHistory history(file);
    history.load();
    assert(runDeferredUntil([&] { return history.writable(); }));
    for (unsigned n = 0; n < 1001; ++n) {
      const auto value = std::to_string(n);
      history.append({.expression = "0+" + value, .angle = desk_calc::Angle::Degrees}, value);
    }
    assert(history.entries().size() == 1000);
    assert(history.entries().front()->value == "1");
    history.setPinned(history.entries().front()->id, true);
    history.flush();
  }
  barrier();

  {
    CalculatorHistory history(file);
    history.load();
    assert(runDeferredUntil([&] { return history.writable(); }));
    assert(history.entries().size() == 1000);
    assert(history.entries().front()->pinned);
    assert(history.entries().front()->settings.expression == "0+1");
    assert(history.entries().back()->value == "1000");
  }

  auto textOf = [](const fs::path& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };

  std::ofstream(file, std::ios::trunc) << "[{corrupt";
  {
    CalculatorHistory history(file);
    history.load();
    assert(runDeferredUntil([&] { return history.writable(); }));
    assert(history.entries().empty());
    assert(textOf(file) == "[{corrupt");
    history.append({.expression = "1+1"}, "2");
  }
  barrier();
  assert(textOf(file.string() + ".broken") == "[{corrupt");

  // A bad entry beside a good one: the good one stays, and the whole old file is kept.
  const std::string mixed = R"([{"id":1,"time":1,"expression":"2+2","locale":"C","angle":1,"radix":10,"word":64,)"
                            R"("signed":true,"integer":false,"value":"4","pinned":false},{"id":2}])";
  std::ofstream(file, std::ios::trunc) << mixed;
  {
    CalculatorHistory history(file);
    history.load();
    assert(runDeferredUntil([&] { return history.writable(); }));
    assert(history.entries().size() == 1 && history.entries().front()->value == "4");
    history.append({.expression = "3+3"}, "6");
  }
  barrier();
  assert(textOf(file.string() + ".broken-2") == mixed);
  {
    CalculatorHistory history(file);
    history.load();
    assert(runDeferredUntil([&] { return history.writable(); }));
    assert(history.entries().size() == 2 && history.entries().back()->value == "6");
  }

  // Clear history leaves nothing of an old text behind, not the copies and not a damaged file.
  std::ofstream(file, std::ios::trunc) << "[{corrupt again";
  std::ofstream(file.string() + ".bad") << "[older";
  {
    CalculatorHistory history(file);
    history.load();
    assert(runDeferredUntil([&] { return history.writable(); }));
    history.append({.expression = "4+4"}, "8");
    history.clear();
  }
  barrier();
  barrier();
  assert(textOf(file) == "[]");
  assert(std::distance(fs::directory_iterator(state), fs::directory_iterator{}) == 1);
  fs::remove_all(state);
  return 0;
}
