#include "pipewire/audio_default_requests.h"
#include "tests/test_main.h"

#include <cassert>
#include <chrono>
#include <vector>

using namespace std::chrono_literals;

TEST_MAIN(audio_default_requests) {
  using Request = AudioDefaultRequests::Request;
  using Clock = AudioDefaultRequests::Clock;
  const Clock::time_point start{};
  AudioDefaultRequests queue;
  bool graphMatches = true;
  bool apiReady = false;
  std::vector<std::uint32_t> writes;
  std::vector<std::uint32_t> timedOut;
  auto drain = [&](Clock::time_point now) {
    return queue.drain(now,
        [&](const Request& r) {
          if (!apiReady) return false;
          writes.push_back(r.id);
          return true;
        },
        [&](const Request& r) { timedOut.push_back(r.id); });
  };
  Request autoBuds{2, 200, "buds", "Audio/Sink", start + 5s, true, [&] { return graphMatches; }};
  Request autoHdmi{3, 300, "hdmi", "Audio/Sink", start + 4s, true, {}};
  Request manualSameSink{1, 100, "speakers", "Audio/Sink", start + 4s, false, {}};
  Request manualMic{4, 400, "mic", "Audio/Source", start + 3s, false, {}};
  assert(autoBuds.matches("Audio/Sink", "buds", "200"));
  assert(!autoBuds.matches("Audio/Sink", "buds", "201"));
  assert(!autoBuds.matches("Audio/Sink", "other", "200"));
  assert(!autoBuds.matches("Audio/Source", "buds", "200"));

  queue.submit(autoBuds, start);
  queue.submit(autoHdmi, start);
  assert(drain(start) == start + 4s);
  queue.submit(manualSameSink, start + 1s);
  queue.submit(autoBuds, start + 2s); // An automatic arrival cannot replace queued manual intent.
  queue.submit(manualMic, start + 2s);
  assert(drain(start + 2s) == start + 3s);
  apiReady = true;
  (void)drain(start + 2s);
  assert((writes == std::vector<std::uint32_t>{1, 4}));

  queue.submit(autoBuds, start);
  graphMatches = false;
  (void)drain(start + 1s);
  assert(writes.size() == 2);
  graphMatches = true;
  queue.submit(autoBuds, start);
  (void)drain(start + 5s);
  assert(writes.size() == 2 && (timedOut == std::vector<std::uint32_t>{2}));

  queue.submit(autoBuds, start);
  queue.cancel("Audio/Sink"); // Port change/reselection need not write a new default.
  (void)drain(start + 1s);
  assert(writes.size() == 2);
  return 0;
}
