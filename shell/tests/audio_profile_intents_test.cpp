#include "pipewire/audio_default_requests.h"
#include "pipewire/audio_profile_intents.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <string_view>

using namespace std::chrono_literals;
using Dir = AudioProfileIntents::Direction;
using Clock = AudioProfileIntents::Clock;
constexpr Clock::time_point start{};
constexpr AudioPortId speakers{.card = 40, .profile = 7, .index = 1};
constexpr AudioPortId headphones{.card = 40, .profile = 9, .index = 2};
constexpr AudioPortId headsetMic{.card = 40, .profile = 8, .index = 3};
constexpr AudioPortId webcamMic{.card = 41, .profile = 3, .index = 4};

static void manualOwnership() {
  AudioProfileIntents intents;
  TEST_CHECK(!intents.blocksAutomaticOutput(start));
  intents.begin(Dir::Output, speakers, start + 6s);
  const auto speaker = intents.ticket(Dir::Output);
  intents.begin(Dir::Input, webcamMic, start + 6s);
  const auto webcam = intents.ticket(Dir::Input);
  TEST_CHECK(intents.blocksAutomaticOutput(start + 1s));
  TEST_CHECK(intents.isCurrent(speaker) && intents.isCurrent(webcam));

  intents.cancel(Dir::Input); // direct input selection cannot retire pending output
  TEST_CHECK(intents.isCurrent(speaker) && !intents.isCurrent(webcam));
  intents.begin(Dir::Input, headsetMic, start + 6s); // same card profile affects both directions
  TEST_CHECK(!intents.isCurrent(speaker) && !intents.blocksAutomaticOutput(start + 2s));
  const auto mic = intents.ticket(Dir::Input);
  intents.begin(Dir::Output, headphones, start + 6s);
  TEST_CHECK(!intents.isCurrent(mic));
  auto* current = intents.pending(Dir::Output, start + 2s);
  TEST_CHECK(current && current->port == headphones);
  const auto old = intents.ticket(Dir::Output);
  intents.cancel(Dir::Output); // a later direct output or reselect wins
  TEST_CHECK(!intents.isCurrent(old) && !intents.blocksAutomaticOutput(start + 2s));
}

static void completionAndRemoval() {
  AudioProfileIntents intents;
  intents.begin(Dir::Output, speakers, start + 6s);
  const auto before = intents.ticket(Dir::Output);
  auto* pending = intents.pending(Dir::Output, start + 5s);
  TEST_CHECK(pending && pending->deadline == start + 6s);
  // Publishing a route, or queueing work in the mixer, is not effective confirmation.
  pending->routeSent = true;
  const AudioProfileIntents::Target old{30, 300, "speakers"};
  const AudioProfileIntents::Target replacement{30, 301, "speakers"};
  intents.selectTarget(Dir::Output, old);
  TEST_CHECK(intents.ownsTarget(before, old) && !intents.ownsTarget(before, replacement));
  intents.clearTarget(Dir::Output); // the old route or node disappeared
  TEST_CHECK(!intents.ownsTarget(before, old));
  intents.selectTarget(Dir::Output, replacement);
  TEST_CHECK(intents.ownsTarget(before, replacement) && !intents.ownsTarget(before, old));
  TEST_CHECK(intents.pending(Dir::Output, start + 5s)->deadline == start + 6s);
  TEST_CHECK(intents.blocksAutomaticOutput(start + 5s));
  intents.confirm(Dir::Output);
  TEST_CHECK(!intents.blocksAutomaticOutput(start + 5s) && intents.ownsTarget(before, replacement));
  intents.removeCard(speakers.card);
  TEST_CHECK(!intents.isCurrent(before));
  intents.begin(Dir::Output, speakers, start + 8s); // recycled card ID, different ownership
  TEST_CHECK(intents.isCurrent(intents.ticket(Dir::Output)) && !intents.isCurrent(before));
  TEST_CHECK(!intents.blocksAutomaticOutput(start + 8s));
  TEST_CHECK(intents.pending(Dir::Output, start + 8s) == nullptr);
  const auto stale = intents.ticket(Dir::Output);
  intents.reset();
  TEST_CHECK(!intents.isCurrent(stale));
}

static void deferredAutomaticVersusManualProfile() {
  AudioProfileIntents intents;
  AudioDefaultRequests requests;
  int writes = 0;
  auto observed = start;
  std::uint64_t revision = 1;
  const auto automatic = [&](std::uint64_t capturedRevision) {
    return AudioDefaultRequests::Request{
        .id = 12, .serial = 200, .name = "earbuds", .mediaClass = "Audio/Sink", .expires = start + 7s,
        .automatic = true,
        .stillValid = [&, capturedRevision] {
          return revision == capturedRevision && !intents.blocksAutomaticOutput(observed);
        },
    };
  };
  auto drain = [&](auto now) {
    observed = now;
    (void)requests.drain(now, [&](const auto& request) {
      ++writes;
      return request.matches(request.mediaClass, request.name, std::to_string(request.serial));
    }, [](const auto&) {});
  };

  requests.submit(automatic(revision), start);
  drain(start);
  TEST_CHECK(writes == 1); // ordinary fresh arrival remains eligible when there is no profile pick
  requests.submit(automatic(revision), start);
  // Accepting a real manual output profile invalidates even if its node hasn't appeared.
  const auto older = revision++;
  requests.cancel("Audio/Sink");
  intents.begin(Dir::Output, speakers, start + 6s);
  requests.submit(automatic(older), start + 1s);
  drain(start + 1s);
  requests.submit(automatic(revision), start + 2s);
  drain(start + 2s);
  TEST_CHECK(writes == 1); // neither the queued/initiated old arrival nor a new arrival during the hold wins

  const auto ticket = intents.ticket(Dir::Output);
  const AudioProfileIntents::Target target{30, 300, "speakers"};
  intents.selectTarget(Dir::Output, target);
  requests.submit({
      .id = 30, .serial = 300, .name = "speakers", .mediaClass = "Audio/Sink", .expires = start + 6s,
      .automatic = false, .stillValid = [&] { return intents.ownsTarget(ticket, target); },
  }, start + 3s);
  ++revision;
  intents.cancel(Dir::Output); // later direct manual has priority, even before mixer got a graph update
  drain(start + 4s);
  TEST_CHECK(writes == 1);
  requests.submit(automatic(revision), start + 5s);
  drain(start + 5s);
  TEST_CHECK(writes == 2);
}

TEST_MAIN(audio_profile_intents) {
  manualOwnership();
  completionAndRemoval();
  deferredAutomaticVersusManualProfile();
  return 0;
}
