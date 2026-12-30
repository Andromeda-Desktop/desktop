#include "shell/setup/setup_folder_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <random>
#include <string>
#include <vector>

namespace {

  using setup::FolderEffect;
  using setup::FolderState;

  setup::FileStamps stamps(int document) { return {{.there = true, .size = static_cast<std::uint64_t>(document)}}; }

  // The helper, the watches and the timers around one FolderModel, moved one random step at a time.
  struct World {
    struct Run {
      LatestRequest::Ticket ticket;
      int step = 0;  // the write, its answer, the status, its answer
      int paths = 0; // the watch list its status named
    };

    setup::FolderModel model;
    bool kept = false;
    bool timers = false;
    int data = 0;     // what an export reads
    int written = -1; // the data in the folder
    int read = -1;    // the data the last write looked at
    int document = 0; // the folder's documents
    int ours = 0;     // the documents the helper wrote last
    int seen = -1;    // the documents the last answered status saw
    int looked = -1;
    int paths = 1;    // names in the helper's watch list
    int watching = 0; // names watched
    int dataEvents = 0;
    int ownEvents = 0;
    int started = 0;
    std::vector<Run> runs;

    setup::WatchList list(int count) const {
      setup::WatchList out;
      for (int i = 0; i < count; ++i) {
        out.files.insert("/data/" + std::to_string(i));
      }
      return out;
    }

    bool running() const {
      return std::ranges::any_of(runs, [&](const Run& run) { return model.current(run.ticket); });
    }

    void take(FolderEffect effect, bool wasRunning) {
      switch (effect) {
      case FolderEffect::None:
        break;
      case FolderEffect::Wait:
        TEST_CHECK(!timers);
        timers = true;
        break;
      case FolderEffect::Postpone:
        TEST_CHECK(timers);
        break;
      case FolderEffect::Run:
        TEST_CHECK(!wasRunning); // one run at a time
        timers = false;
        ++started;
        runs.push_back({.ticket = model.ticket()});
        break;
      case FolderEffect::Stop:
        timers = false;
        watching = 0;
        break;
      }
    }

    template <typename Event> void send(Event event) {
      const bool wasRunning = running();
      take(event(), wasRunning);
    }

    void changeOutside() {
      document += 1000;
      ++ownEvents;
    }

    void changeData() {
      ++data;
      ++dataEvents;
    }

    void turnOn() {
      if (kept) {
        return;
      }
      kept = true;
      ours = document;
      written = data;
      watching = paths;
      send([&] { return model.watched(list(watching)); });
      send([&] { return model.kept(); });
    }

    void turnOff() {
      kept = false;
      send([&] { return model.dropped(); });
    }

    void deliverData() {
      --dataEvents;
      if (kept) {
        send([&] { return model.changed(); });
      }
    }

    void deliverOwn() {
      --ownEvents;
      if (kept) {
        send([&] { return model.ownChanged(stamps(document)); });
      }
    }

    void fire() {
      timers = false;
      send([&] { return model.due(); });
    }

    void advance(std::size_t index) {
      Run& run = runs[index];
      if (!model.current(run.ticket)) {
        // A late answer changes nothing.
        const FolderState before = model.state();
        model.wrote(run.ticket, stamps(document + 1));
        TEST_CHECK(model.ended(run.ticket, stamps(document + 2)) == FolderEffect::None);
        TEST_CHECK(model.state() == before);
        runs.erase(runs.begin() + static_cast<std::ptrdiff_t>(index));
        return;
      }
      switch (run.step++) {
      case 0:
        read = data;
        if (document == ours && written != data) {
          document += 1;
          ours = document;
          written = data;
          ++ownEvents;
        }
        break;
      case 1:
        model.wrote(run.ticket, stamps(document));
        break;
      case 2:
        looked = document;
        run.paths = paths;
        break;
      default: {
        const Run done = run;
        runs.erase(runs.begin() + static_cast<std::ptrdiff_t>(index));
        seen = looked;
        watching = done.paths;
        // Still on its way while the answer is read: nothing may start a second one.
        take(model.watched(list(watching)), true);
        take(model.ended(done.ticket, stamps(document)), false);
        break;
      }
      }
    }

    void check() const {
      TEST_CHECK(timers == (model.state() == FolderState::Settling));
      TEST_CHECK(running() == (model.state() == FolderState::Writing || model.state() == FolderState::WritingAgain));
      TEST_CHECK(kept == (model.state() != FolderState::Off));
      // At rest with no event on its way, nothing is unseen: no event is lost.
      if (model.state() == FolderState::Idle) {
        TEST_CHECK(dataEvents > 0 || read == data);
        TEST_CHECK(ownEvents > 0 || seen == document);
      }
    }

    // Lets everything that is on its way arrive, in any order.
    void drain(std::mt19937& random) {
      const int before = started;
      const int events = dataEvents + ownEvents;
      for (int steps = 0; dataEvents > 0 || ownEvents > 0 || timers || !runs.empty(); ++steps) {
        TEST_CHECK(steps < 500); // the write's own events start no endless loop
        std::vector<int> ready;
        if (dataEvents > 0) {
          ready.push_back(0);
        }
        if (ownEvents > 0) {
          ready.push_back(1);
        }
        if (timers) {
          ready.push_back(2);
        }
        if (!runs.empty()) {
          ready.push_back(3);
        }
        switch (ready[random() % ready.size()]) {
        case 0:
          deliverData();
          break;
        case 1:
          deliverOwn();
          break;
        case 2:
          fire();
          break;
        default:
          advance(random() % runs.size());
          break;
        }
        check();
      }
      TEST_CHECK(started - before <= events + 3);
    }
  };

  void randomOrdersLoseNothing() {
    for (unsigned seed = 0; seed < 4000; ++seed) {
      std::mt19937 random(seed);
      World world;
      for (int step = 0; step < 150; ++step) {
        switch (random() % 16) {
        case 0:
          world.turnOn();
          break;
        case 1:
          if (random() % 4 == 0) {
            world.turnOff();
          }
          break;
        case 2:
          world.changeData();
          break;
        case 3:
          world.changeOutside();
          break;
        case 4:
          // A watched change that brings a new name into the list.
          ++world.paths;
          world.changeData();
          break;
        case 5:
          // The new name changes before it is watched: no event tells of it.
          if (world.paths > world.watching) {
            ++world.data;
          }
          break;
        case 6:
          if (world.dataEvents > 0) {
            world.deliverData();
          }
          break;
        case 7:
          if (world.ownEvents > 0) {
            world.deliverOwn();
          }
          break;
        case 8:
          if (world.timers) {
            world.fire();
          }
          break;
        default:
          if (!world.runs.empty()) {
            world.advance(random() % world.runs.size());
          }
          break;
        }
        world.check();
      }
      world.drain(random);
      if (world.kept) {
        TEST_CHECK(world.model.state() == FolderState::Idle);
        TEST_CHECK(world.read == world.data);
        TEST_CHECK(world.seen == world.document);
      }
    }
  }

  void offLeavesNothingBehind() {
    setup::FolderModel model;
    TEST_CHECK(model.changed() == FolderEffect::None && model.due() == FolderEffect::None);
    TEST_CHECK(model.ownChanged(stamps(1)) == FolderEffect::None && model.dropped() == FolderEffect::None);
    TEST_CHECK(model.state() == FolderState::Off);
    TEST_CHECK(model.kept() == FolderEffect::Run);
    const auto ticket = model.ticket();
    TEST_CHECK(model.dropped() == FolderEffect::Stop);
    TEST_CHECK(!model.current(ticket) && model.ended(ticket, {}) == FolderEffect::None);
    TEST_CHECK(model.state() == FolderState::Off);
  }

  void aRunWaitsOutTheChangesDuringIt() {
    setup::FolderModel model;
    TEST_CHECK(model.kept() == FolderEffect::Run);
    TEST_CHECK(model.changed() == FolderEffect::None);
    model.wrote(model.ticket(), stamps(1));
    TEST_CHECK(model.ended(model.ticket(), stamps(1)) == FolderEffect::Wait);
    TEST_CHECK(model.changed() == FolderEffect::Postpone);
    TEST_CHECK(model.due() == FolderEffect::Run);
    model.wrote(model.ticket(), stamps(2));
    TEST_CHECK(model.ended(model.ticket(), stamps(2)) == FolderEffect::None);
    // The write's own events say nothing new.
    TEST_CHECK(model.ownChanged(stamps(2)) == FolderEffect::None);
    TEST_CHECK(model.ownChanged(stamps(3)) == FolderEffect::Wait);
  }

  void aChangeFromOutsideIsAnnouncedOnce() {
    setup::FolderModel model;
    TEST_CHECK(!model.announce(false, stamps(1)));
    TEST_CHECK(model.announce(true, stamps(2)) && !model.announce(true, stamps(2)));
    TEST_CHECK(model.announce(true, stamps(3)));
    TEST_CHECK(!model.announce(false, stamps(3)) && model.announce(true, stamps(3)));
    // A folder the user just chose is known to them.
    model.known(stamps(4));
    TEST_CHECK(!model.announce(true, stamps(4)));
  }

  void aFailedQuestionIsAskedAgain() {
    setup::FolderModel model;
    TEST_CHECK(model.ask() == FolderEffect::Ask);
    for (int retry = 0; retry < setup::kFolderRetries; ++retry) {
      TEST_CHECK(model.unanswered() == FolderEffect::Retry);
      TEST_CHECK(model.settings() == FolderEffect::None && model.changed() == FolderEffect::None);
      TEST_CHECK(model.due() == FolderEffect::Ask);
    }
    // From now on only a change of the settings, or of ours, asks again.
    TEST_CHECK(model.unanswered() == FolderEffect::None && model.state() == FolderState::Parked);
    TEST_CHECK(model.due() == FolderEffect::None);
    TEST_CHECK(model.settings() == FolderEffect::Ask);
    TEST_CHECK(model.unanswered() == FolderEffect::None && model.state() == FolderState::Parked);
    TEST_CHECK(model.ask() == FolderEffect::Ask);
    TEST_CHECK(model.kept() == FolderEffect::Run);
    // An answer starts the count anew.
    TEST_CHECK(model.dropped() == FolderEffect::Stop && model.settings() == FolderEffect::None);
    TEST_CHECK(model.ask() == FolderEffect::Ask && model.unanswered() == FolderEffect::Retry);
    TEST_CHECK(model.ask() == FolderEffect::Ask && model.dropped() == FolderEffect::Stop);
    TEST_CHECK(model.state() == FolderState::Off);
  }

  void eachProblemIsToldOnce() {
    using setup::FolderProblem;
    const auto kind = [](const char* code, bool there) {
      return setup::folderProblem({.code = code, .message = {}, .hint = {}}, there);
    };
    TEST_CHECK(kind("newer-format", true) == FolderProblem::Newer);
    TEST_CHECK(kind("no-space", true) == FolderProblem::NoSpace);
    TEST_CHECK(kind("not-found", false) == FolderProblem::Missing);
    TEST_CHECK(kind("not-found", true) == FolderProblem::Other);
    TEST_CHECK(kind("failed", false) == FolderProblem::Other);

    setup::FolderModel model;
    TEST_CHECK(!model.recovered());
    TEST_CHECK(model.complain(FolderProblem::Missing) && !model.complain(FolderProblem::Missing));
    TEST_CHECK(model.complain(FolderProblem::Other) && !model.complain(FolderProblem::Missing));
    TEST_CHECK(model.recovered() && !model.recovered());
    TEST_CHECK(model.complain(FolderProblem::Missing));
  }

} // namespace

TEST_MAIN(setup_folder_model) {
  offLeavesNothingBehind();
  aRunWaitsOutTheChangesDuringIt();
  aChangeFromOutsideIsAnnouncedOnce();
  aFailedQuestionIsAskedAgain();
  eachProblemIsToldOnce();
  randomOrdersLoseNothing();
  return 0;
}
