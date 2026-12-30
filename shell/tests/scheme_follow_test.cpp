// The shell's theme mode and the scheme saved at the compositor agree after any order of theme switches, imports with
// their undo, choices of other programs, late reloads and late messages.
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "theme/scheme_follow.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <random>
#include <string>

namespace {

  enum class Step : std::uint8_t {
    UserSwitch,
    Import,
    Undo,
    OtherProgram,
    LiveAppearance,
    Reload,
    CompositorReads,
    ShellReads,
    Count,
  };

  std::string other(const std::string& scheme) { return scheme == "light" ? "dark" : "light"; }

  struct World {
    SchemeFollow follow;
    std::string modeFile = "light"; // the shell's file
    std::string mode = "light";     // what the shell has read of it
    std::string saved = "light";    // the compositor's file and value
    std::string view = "light";     // the last value the shell was told
    std::uint32_t sent = 0;
    std::uint32_t answered = 0;

    struct Request {
      std::string scheme;
      std::uint32_t generation = 0;
    };
    struct Event {
      std::string scheme;
      std::optional<std::uint32_t> applied;
    };
    std::deque<Request> requests;
    std::deque<Event> events;

    struct Waiting {
      std::string chosen;
      std::string before;
    };
    std::deque<Waiting> waiting;
    struct Before {
      std::string mode;
      std::string saved;
    };
    std::optional<Before> undo;

    [[nodiscard]] bool settled() const { return sent == answered; }

    void flush() {
      if (const auto wanted = follow.take(view, settled(), false)) {
        requests.push_back({.scheme = *wanted, .generation = ++sent});
      }
    }

    void publish() {
      follow.publish(mode);
      flush();
    }

    void decide(const Waiting& choice) {
      const bool adopted = mode == choice.before && mode != choice.chosen;
      follow.decided();
      if (adopted) {
        mode = modeFile = choice.chosen;
      }
      publish();
    }

    void look() {
      const auto chosen = follow.seen(view, settled(), false);
      flush();
      if (chosen) {
        if (modeFile != mode) {
          waiting.push_back({.chosen = *chosen, .before = mode});
        } else {
          decide({.chosen = *chosen, .before = mode});
        }
      }
    }

    void save(const std::string& scheme) {
      if (saved != scheme) {
        saved = scheme;
        events.push_back({.scheme = scheme, .applied = {}});
      }
    }

    void run(Step step) {
      switch (step) {
      case Step::UserSwitch:
        if (modeFile == mode) {
          mode = modeFile = other(mode);
          publish();
        }
        break;
      case Step::Import:
        if (!undo) {
          undo = Before{.mode = modeFile, .saved = saved};
          modeFile = other(modeFile);
        }
        break;
      case Step::Undo:
        if (undo) {
          modeFile = undo->mode;
          save(undo->saved);
          undo.reset();
        }
        break;
      case Step::OtherProgram:
        save(other(saved));
        break;
      case Step::LiveAppearance:
        publish();
        break;
      case Step::Reload:
        if (mode != modeFile) {
          mode = modeFile;
          publish();
        }
        for (; !waiting.empty(); waiting.pop_front()) {
          decide(waiting.front());
        }
        break;
      case Step::CompositorReads:
        if (!requests.empty()) {
          save(requests.front().scheme);
          events.push_back({.scheme = saved, .applied = requests.front().generation});
          requests.pop_front();
        }
        break;
      case Step::ShellReads:
        if (!events.empty()) {
          const Event event = events.front();
          events.pop_front();
          view = event.scheme;
          answered = event.applied.value_or(answered);
          look();
        }
        break;
      case Step::Count:
        break;
      }
    }

    void rest() {
      for (int guard = 0; !requests.empty() || !events.empty() || !waiting.empty() || mode != modeFile; ++guard) {
        TEST_CHECK(guard < 64);
        run(Step::Reload);
        run(Step::CompositorReads);
        run(Step::ShellReads);
      }
    }
  };

} // namespace

TEST_MAIN(scheme_follow) {
  std::mt19937 rng(20261224);
  std::uniform_int_distribution<int> pick(0, static_cast<int>(Step::Count) - 1);
  const auto random = [&] { return static_cast<Step>(pick(rng)); };
  const auto late = [&](World& world, const std::string& stays = {}) {
    constexpr Step kLate[] = {Step::Reload, Step::CompositorReads, Step::ShellReads, Step::LiveAppearance};
    for (int i = 0; i < 8; ++i) {
      world.run(kLate[pick(rng) % 4]);
      TEST_CHECK(stays.empty() || world.saved == stays);
    }
  };
  for (int run = 0; run < 20000; ++run) {
    World world;
    world.publish();
    world.look();
    for (int i = 0; i < 30; ++i) {
      world.run(random());
    }
    world.rest();
    TEST_CHECK(world.saved == world.modeFile);
    TEST_CHECK(world.view == world.saved);

    world.undo.reset();
    const std::string before = world.modeFile;
    world.run(Step::Import);
    late(world);
    world.run(Step::Undo);
    late(world);
    world.rest();
    TEST_CHECK(world.modeFile == before);
    TEST_CHECK(world.saved == before);

    // Once all is at rest, an undo shows at once and the imported scheme never comes back.
    world.run(Step::Import);
    world.rest();
    world.run(Step::Undo);
    late(world, before);
    world.rest();
    TEST_CHECK(world.modeFile == before);

    world.run(Step::OtherProgram);
    late(world, other(before));
    world.rest();
    TEST_CHECK(world.modeFile == other(before));
    TEST_CHECK(world.saved == other(before));
  }
  return 0;
}
