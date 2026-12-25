// Model and hand tests of the screen recorder's state.
//
// Model: seeded random commands and replies (also late, repeated and unknown ones) and a small world that carries out
// the effects. Invariants after every step: at most one recording is not ending; every effect is for a pipeline that
// lives and can do it; a reply that nothing waits for changes nothing; exports touch no recording. At the end: every
// recording was saved, failed with one message, or cancelled before its first picture, and each saved length is the
// time that was not paused.
#include "capture/recording_state.h"

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <print>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

using namespace recording;
using namespace std::chrono_literals;

namespace {

  template <class... F> struct Overload : F... {
    using F::operator()...;
  };

  int g_failures = 0;
  std::string g_where;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      if (g_failures <= 20) {
        std::println(stderr, "FAIL {}: {}", g_where, what);
      }
    }
  }

  const Source kScreen = capture_session::ScreenTarget{.output = "DP-1"};

  // ---- by hand ---------------------------------------------------------------------------------------------------

  struct Run {
    State state;
    std::vector<Effect> effects;
    void operator()(const Event& event) {
      Transition next = transition(std::move(state), event);
      state = std::move(next.state);
      effects = std::move(next.effects);
    }
    template <class E> const E* has() const {
      for (const Effect& effect : effects) {
        if (const E* e = std::get_if<E>(&effect)) {
          return e;
        }
      }
      return nullptr;
    }
    const Saved* savedLast() const { return state.last ? std::get_if<Saved>(&*state.last) : nullptr; }
  };

  Run recordingSince(Time at, Sound sound = {}) {
    Run run;
    run(Start{.source = kScreen, .options = {.sound = sound, .pointer = true, .leftOut = {}}});
    run(Started{.id = 1, .at = at});
    return run;
  }

  void testPauseAndStop() {
    g_where = "pause and stop";
    Run run = recordingSince(10s);
    check(std::holds_alternative<Running>(run.state.phase), "it runs");
    run(Start{.source = kScreen, .options = {}});
    check(run.effects.empty() && run.state.lastId == 1, "a second start changes nothing");
    run(Pause{14s});
    check(run.has<PausePipeline>() != nullptr && recordedLength(run.state.phase, 99s) == 4s, "4 s, then paused");
    run(Pause{15s});
    check(run.effects.empty(), "a second pause changes nothing");
    run(Resume{20s});
    check(recordedLength(run.state.phase, 23s) == 7s, "the pause is not counted");
    run(Stop{25s});
    check(run.has<EndFile>() != nullptr && std::holds_alternative<Idle>(run.state.phase), "stop ends the file");
    run(Start{.source = kScreen, .options = {}});
    check(run.has<StartPipeline>() != nullptr && run.has<StartPipeline>()->id == 2, "a new one starts meanwhile");
    run(FileEnded{.id = 1, .file = "a.mp4", .at = 26s});
    check(run.savedLast() != nullptr && run.savedLast()->length == 9s, "9 s are saved");
    check(run.has<OfferTrim>() != nullptr && run.has<OfferTrim>()->length == 9s, "and can be shortened");
    check(std::holds_alternative<Starting>(run.state.phase), "the new one goes on");
  }

  void testEndings() {
    const auto ended = [](const Event& event, Ending ending, bool paused) {
      g_where = std::format("ending {}{}", static_cast<int>(ending), paused ? ", paused" : "");
      Run run = recordingSince(10s);
      if (paused) {
        run(Pause{12s});
      }
      run(event);
      check(run.has<EndFile>() != nullptr, "the file is ended properly");
      run(FileEnded{.id = 1, .file = "a.mp4", .at = 21s});
      const Saved* saved = run.savedLast();
      check(saved != nullptr && saved->ending == ending && saved->file == "a.mp4", "it is saved, with the reason");
      check(saved != nullptr && saved->length == (paused ? 2s : 10s), "its length");
      check((run.has<OfferTrim>() != nullptr) == (ending == Ending::Stopped), "only a stop by the user offers to trim");
    };
    for (const bool paused : {false, true}) {
      ended(Stop{20s}, Ending::Stopped, paused);
      ended(ScreenLocked{20s}, Ending::Locked, paused);
      ended(DiskLow{20s}, Ending::DiskFull, paused);
      ended(ShellQuits{20s}, Ending::ShellQuit, paused);
      ended(SourceGone{.id = 1, .ending = Ending::ScreenRemoved, .at = 20s}, Ending::ScreenRemoved, paused);
      ended(SourceGone{.id = 1, .ending = Ending::WindowClosed, .at = 20s}, Ending::WindowClosed, paused);
    }

    g_where = "the encoder breaks";
    Run run = recordingSince(10s);
    run(PipelineBroke{.id = 1, .file = "a.mp4", .reason = "no memory", .plays = true, .at = 13s});
    check(run.has<DropPipeline>() != nullptr && run.has<DropPipeline>()->keepFile, "the file stays");
    check(
        run.savedLast() != nullptr
            && *run.savedLast()
                == Saved{.id = 1, .file = "a.mp4", .length = 3s, .ending = Ending::Broke, .reason = "no memory"},
        "what there is is saved, with the reason"
    );
    run = recordingSince(10s);
    run(PipelineBroke{.id = 1, .file = "a.mp4", .reason = "no memory", .plays = false, .at = 13s});
    check(run.has<DropPipeline>() != nullptr && !run.has<DropPipeline>()->keepFile, "a file with nothing in it goes");
    check(run.state.last == Outcome(Failed{.id = 1, .reason = "no memory"}), "it failed");

    g_where = "the file does not end";
    run = recordingSince(10s);
    run(Stop{20s});
    run(EndTooLate{.id = 1, .file = "a.mp4"});
    check(run.has<DropPipeline>() != nullptr && run.has<DropPipeline>()->keepFile, "the file stays");
    check(run.savedLast() != nullptr, "it is saved");
  }

  void testBeforeTheFirstPicture() {
    g_where = "before the first picture";
    const auto started = [] {
      Run run;
      run(Start{.source = kScreen, .options = {}});
      return run;
    };
    for (const Event& event : {Event(Stop{1s}), Event(ScreenLocked{1s}), Event(ShellQuits{1s})}) {
      Run run = started();
      run(event);
      check(run.has<DropPipeline>() != nullptr && run.effects.size() == 1, "it is dropped without a word");
      run(Started{.id = 1, .at = 2s});
      check(run.effects.empty() && std::holds_alternative<Idle>(run.state.phase), "a late start changes nothing");
    }
    for (const Event& event : {
             Event(SourceGone{.id = 1, .ending = Ending::WindowClosed, .at = 1s}),
             Event(SourceGone{.id = 1, .ending = Ending::ScreenRemoved, .at = 1s}),
             Event(DiskLow{1s}),
             Event(FileEnded{.id = 1, .file = "a.mp4", .at = 1s}),
             Event(PipelineBroke{.id = 1, .file = "a.mp4", .reason = {}, .plays = true, .at = 1s}),
             Event(PipelineBroke{.id = 1, .file = "a.mp4", .reason = {}, .plays = false, .at = 1s}),
         }) {
      Run run = started();
      run(event);
      const auto* told = run.has<TellUser>();
      const auto* failed = told != nullptr ? std::get_if<Failed>(&told->outcome) : nullptr;
      check(failed != nullptr && !failed->reason.empty(), "every end without a user's cancel carries a reason");
      const auto* gone = std::get_if<SourceGone>(&event);
      const Ending ending = gone != nullptr        ? gone->ending
          : std::holds_alternative<DiskLow>(event) ? Ending::DiskFull
                                                   : Ending::Broke;
      check(failed != nullptr && failed->ending == ending, "the message can name what ended it");
    }
    Run run = started();
    run(StartFailed{.id = 1, .reason = "no encoder"});
    check(run.state.last == Outcome(Failed{.id = 1, .reason = "no encoder"}), "a failed start is told");
  }

  void testSound() {
    g_where = "sound";
    Run run;
    run(Start{
        .source = kScreen, .options = {.sound = {.microphone = false, .computer = true}, .pointer = true, .leftOut = {}}
    });
    run(SetSound{{.microphone = true, .computer = false}});
    check(run.effects.empty(), "switched before the first picture");
    run(Started{.id = 1, .at = 1s});
    check(
        run.has<ApplySound>() != nullptr && run.has<ApplySound>()->sound == Sound{true, false}, "applied at the start"
    );
    run(SetSound{{.microphone = true, .computer = false}});
    check(run.effects.empty(), "the same again changes nothing");
    run(Pause{2s});
    run(SetSound{{.microphone = false, .computer = false}});
    check(run.has<ApplySound>() != nullptr, "switched while paused");
    run(Resume{3s});
    const auto* running = std::get_if<Running>(&run.state.phase);
    check(running != nullptr && running->options.sound == Sound{}, "kept when it goes on");
    run(SetSound{{.microphone = true, .computer = true}});
    run(SoundLost{.id = 1, .sound = {.microphone = true, .computer = false}, .reason = "unplugged"});
    running = std::get_if<Running>(&run.state.phase);
    check(run.has<TellSoundLost>() != nullptr, "a lost microphone is told");
    check(running != nullptr && running->options.sound == Sound{false, true}, "and only it goes off");
    run(SoundLost{.id = 1, .sound = {.microphone = true, .computer = false}, .reason = "unplugged"});
    check(run.effects.empty(), "told once");
  }

  // ---- model -----------------------------------------------------------------------------------------------------

  struct Pipeline {
    enum class Stage { Building, Runs, Paused, Ending } stage = Stage::Building;
    Time since{};
    Time kept{};
  };

  struct World {
    std::map<Id, Pipeline> pipelines;
    std::set<Id> exports;
    std::map<Id, Time> expected; // what a saved recording must be long
    std::map<Id, int> told;
    std::set<Id> everRan;
    std::set<Id> all;

    void carryOut(const Effect& effect, Time now) {
      const auto live = [&](Id id) -> Pipeline& {
        check(pipelines.contains(id), std::format("an effect for a pipeline that is gone, {}", id));
        return pipelines[id];
      };
      std::visit(
          Overload{
              [&](const StartPipeline& e) {
                check(all.insert(e.id).second, "an id is used once");
                for (const auto& [id, p] : pipelines) {
                  check(p.stage == Pipeline::Stage::Ending, "one recording at a time");
                }
                pipelines[e.id] = {};
              },
              [&](const PausePipeline& e) {
                Pipeline& p = live(e.id);
                check(p.stage == Pipeline::Stage::Runs, "pauses what runs");
                p.kept += e.at - p.since;
                p.stage = Pipeline::Stage::Paused;
              },
              [&](const ResumePipeline& e) {
                Pipeline& p = live(e.id);
                check(p.stage == Pipeline::Stage::Paused, "resumes what is paused");
                p.since = e.at;
                p.stage = Pipeline::Stage::Runs;
              },
              [&](const ApplySound& e) {
                check(live(e.id).stage != Pipeline::Stage::Ending, "no sound for a file that ends");
              },
              [&](const EndFile& e) {
                Pipeline& p = live(e.id);
                check(
                    p.stage == Pipeline::Stage::Runs || p.stage == Pipeline::Stage::Paused,
                    "ends a file once it has a picture"
                );
                if (p.stage == Pipeline::Stage::Runs) {
                  p.kept += now - p.since;
                }
                p.stage = Pipeline::Stage::Ending;
                expected[e.id] = p.kept;
              },
              [&](const DropPipeline& e) {
                Pipeline& p = live(e.id);
                if (p.stage == Pipeline::Stage::Runs) {
                  p.kept += now - p.since;
                }
                expected.try_emplace(e.id, p.kept);
                pipelines.erase(e.id);
              },
              [&](const OfferTrim& e) { check(told.contains(e.id), "trimming comes after the message"); },
              [&](const StartExport& e) {
                check(all.insert(e.id).second, "an id is used once");
                exports.insert(e.id);
              },
              [&](const StopExport& e) { check(exports.erase(e.id) == 1, "stops an export that runs"); },
              [&](const TellUser& e) {
                std::visit(
                    Overload{
                        [&](const Saved& s) {
                          ++told[s.id];
                          check(everRan.contains(s.id), "only a recording with a picture is saved");
                          check(
                              s.length == expected[s.id],
                              std::format("{} ns long, not {}", s.length.count(), expected[s.id].count())
                          );
                        },
                        [&](const Failed& f) {
                          ++told[f.id];
                          check(!f.reason.empty(), "a failure gives a reason");
                        },
                    },
                    e.outcome
                );
              },
              [&](const TellSoundLost& e) {
                check(live(e.id).stage != Pipeline::Stage::Ending, "no sound to lose in a file that ends");
              },
              [&](const TellExport& e) {
                check(exports.erase(e.id) == 1, "an export is told once");
                check(e.file.empty() != e.reason.empty(), "saved or failed");
              },
          },
          effect
      );
    }
  };

  // Everything of the state that only recordings may change.
  auto recordingsOf(const State& state) { return std::tuple(state.phase, state.finishing, state.last); }

  void testModel() {
    std::map<std::size_t, int> events;
    for (unsigned seed = 0; seed < 3000; ++seed) {
      std::mt19937 random(seed);
      const auto one = [&](unsigned in) { return random() % in == 0U; };
      State state;
      World world;
      Time now = 1s;

      const auto feed = [&](const Event& event) {
        g_where = std::format("seed {}, event {}", seed, event.index());
        ++events[event.index()];
        const State before = state;
        // What the world itself does before it replies.
        std::visit(
            Overload{
                [&](const Started& e) {
                  if (auto it = world.pipelines.find(e.id);
                      it != world.pipelines.end() && it->second.stage == Pipeline::Stage::Building) {
                    it->second.stage = Pipeline::Stage::Runs;
                    it->second.since = e.at;
                    world.everRan.insert(e.id);
                  }
                },
                [&](const FileEnded& e) {
                  if (auto it = world.pipelines.find(e.id);
                      it != world.pipelines.end() && it->second.stage == Pipeline::Stage::Ending) {
                    world.pipelines.erase(it);
                  }
                },
                [](const auto&) {},
            },
            event
        );
        const auto known = [&](Id id) { return before.lastId >= id && id > 0; };
        Transition next = transition(std::move(state), event);
        state = std::move(next.state);
        for (const Effect& effect : next.effects) {
          world.carryOut(effect, now);
        }
        std::visit(
            [&]<class E>(const E& e) {
              if constexpr (requires { e.id; }) {
                if (!known(e.id)) {
                  check(state == before && next.effects.empty(), "a reply of nobody changes nothing");
                }
              }
              if constexpr (
                  std::is_same_v<E, Export>
                  || std::is_same_v<E, ExportDone>
                  || std::is_same_v<E, ExportFailed>
                  || std::is_same_v<E, ExportCancelled>
              ) {
                check(recordingsOf(state) == recordingsOf(before), "an export touches no recording");
              }
            },
            event
        );
        check(recordedLength(state.phase, now) >= Time::zero(), "no negative length");
      };

      const auto command = [&] {
        switch (random() % 12U) {
        case 0:
        case 1:
        case 2:
          feed(Start{.source = kScreen, .options = {}});
          break;
        case 3:
        case 4:
          feed(Pause{now});
          break;
        case 5:
        case 6:
          feed(Resume{now});
          break;
        case 7:
          feed(Stop{now});
          break;
        case 8:
          feed(SetSound{{.microphone = one(2), .computer = one(2)}});
          break;
        case 9:
          feed(
              Export{
                  .file = "a.mp4",
                  .range = {.from = 0s, .to = Time(static_cast<int>(random() % 3U))},
                  .format = one(2) ? ExportFormat::Gif : ExportFormat::Video
              }
          );
          break;
        case 10:
          feed(one(2) ? Event(ScreenLocked{now}) : Event(DiskLow{now}));
          break;
        default:
          if (one(4)) {
            feed(ShellQuits{now});
          }
        }
      };
      const auto reply = [&](Id id) {
        switch (random() % 12U) {
        case 0:
        case 1:
        case 2:
          feed(Started{.id = id, .at = now});
          break;
        case 3:
          feed(StartFailed{.id = id, .reason = "x"});
          break;
        case 4:
          feed(SourceGone{.id = id, .ending = one(2) ? Ending::ScreenRemoved : Ending::WindowClosed, .at = now});
          break;
        case 5:
        case 6: {
          // A file ends on request; now and then the source ends by itself.
          const auto it = world.pipelines.find(id);
          if (it == world.pipelines.end() || it->second.stage != Pipeline::Stage::Building) {
            feed(FileEnded{.id = id, .file = "a.mp4", .at = now});
          }
          break;
        }
        case 7:
          feed(PipelineBroke{.id = id, .file = "a.mp4", .reason = "x", .plays = one(2), .at = now});
          break;
        case 8:
          feed(EndTooLate{.id = id, .file = "a.mp4"});
          break;
        case 9:
          feed(SoundLost{.id = id, .sound = {.microphone = one(2), .computer = one(2)}, .reason = "x"});
          break;
        case 10:
          feed(ExportDone{.id = id, .file = "b.gif"});
          break;
        default:
          feed(one(2) ? Event(ExportFailed{.id = id, .reason = "x"}) : Event(ExportCancelled{id}));
        }
      };

      for (int step = 0; step < 120; ++step) {
        now += Time(static_cast<std::int64_t>(random() % 5'000'000'000ULL));
        if (one(2)) {
          command();
        } else {
          reply(random() % (state.lastId + 3U)); // also 0 and ids that do not exist yet
        }
      }

      // Everything comes to an end.
      feed(Stop{now});
      for (int i = 0; i < 1000 && !world.pipelines.empty(); ++i) {
        feed(FileEnded{.id = world.pipelines.begin()->first, .file = "a.mp4", .at = now});
      }
      for (int i = 0; i < 1000 && !world.exports.empty(); ++i) {
        feed(ExportDone{.id = *world.exports.begin(), .file = "b.gif"});
      }
      g_where = std::format("seed {}, the end", seed);
      check(std::holds_alternative<Idle>(state.phase) && state.finishing.empty() && state.exports.empty(), "at rest");
      check(world.pipelines.empty() && world.exports.empty(), "nothing is left running");
      for (const auto& [id, times] : world.told) {
        check(times == 1, "one message for each recording");
      }
      for (const Id id : world.everRan) {
        check(world.told.contains(id), "a recording with a picture ends with a message");
      }
    }
    for (std::size_t i = 0; i < std::variant_size_v<Event>; ++i) {
      check(events[i] > 0, std::format("event {} was tried", i));
    }
  }

} // namespace

int main() {
  testPauseAndStop();
  testEndings();
  testBeforeTheFirstPicture();
  testSound();
  testModel();
  if (g_failures == 0) {
    std::println("recording state: all passed");
  }
  return g_failures == 0 ? 0 : 1;
}
