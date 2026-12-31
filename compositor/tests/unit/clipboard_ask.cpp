#include "shell_link/clipboard_ask.h"

#include "check.h"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>

using andromeda::ClipboardAsk;

namespace {

  enum class Fate : uint8_t { Held, Set, Cancelled, Gone };
  enum class Event : uint8_t { Refused, Allow, Deny, LateAnswer, Expire, Drop, Gone, Focused, ShellLeaves, ShellComes };
  constexpr int kEvents = static_cast<int>(Event::ShellComes) + 1;

  // Random events against a plain model: what each copy came to, which question the shell shows, which apps are quiet.
  void run(uint32_t seed) {
    std::mt19937 random(seed);
    const std::array<std::string, 3> apps{"", "dev.andromeda.Terminal", "dev.other.App"};

    bool shell = true;
    std::optional<uint32_t> shown;
    std::map<int, Fate> fates;
    std::set<std::string> quiet;
    std::optional<int> held;
    std::string heldApp;
    int copies = 0;

    ClipboardAsk ask({
        .ask = [&](uint32_t serial, const std::string&) {
          if (shell) {
            CHECK(!shown || serial > *shown);
            shown = serial;
          }
          return shell;
        },
        .end = [&](uint32_t serial) {
          CHECK(shown == serial);
          shown.reset();
        },
    });
    const auto ends = [&](Fate fate) {
      if (held) {
        CHECK(fates.at(*held) == fate);
        held.reset();
      }
    };

    for (int step = 0; step < 400; ++step) {
      const std::string& app = apps[random() % apps.size()];
      switch (static_cast<Event>(random() % kEvents)) {
      case Event::Refused: {
        const int copy = ++copies;
        fates[copy] = Fate::Held;
        const auto end = [&fates, copy](Fate fate) {
          CHECK(fates.at(copy) == Fate::Held);
          fates[copy] = fate;
        };
        const bool taken = ask.refused(
            app, {.set = [end] { end(Fate::Set); }, .cancel = [end] { end(Fate::Cancelled); }}
        );
        const bool othersWait = held && (app.empty() || heldApp != app);
        CHECK(taken == (shell && !othersWait && !quiet.contains(app)));
        if (taken) {
          ends(Fate::Cancelled);
          held = copy;
          heldApp = app;
        } else {
          end(Fate::Cancelled);
        }
        break;
      }
      case Event::Allow:
        if (shown) {
          ask.answer(*std::exchange(shown, std::nullopt), true);
          ends(Fate::Set);
        }
        break;
      case Event::Deny:
        if (shown) {
          quiet.insert(heldApp);
          ask.answer(*std::exchange(shown, std::nullopt), false);
          ends(Fate::Cancelled);
        }
        break;
      case Event::LateAnswer:
        ask.answer(shown ? *shown - 1 : 0, true);
        break;
      case Event::Expire:
        if (held) {
          quiet.insert(heldApp);
        }
        ask.expire();
        ends(Fate::Cancelled);
        break;
      case Event::Drop:
        ask.drop();
        ends(Fate::Cancelled);
        break;
      case Event::Gone:
        if (held) {
          fates[*held] = Fate::Gone;
        }
        ask.gone();
        ends(Fate::Gone);
        break;
      case Event::Focused:
        ask.focused(app);
        quiet.erase(app);
        quiet.erase("");
        break;
      case Event::ShellLeaves:
        shell = false;
        ask.drop();
        ends(Fate::Cancelled);
        break;
      case Event::ShellComes:
        shell = true;
        break;
      }
      CHECK(ask.holding() == held.has_value());
      CHECK(shown.has_value() == held.has_value());
      for (const auto& [copy, fate] : fates) {
        CHECK((fate == Fate::Held) == (held == copy));
      }
    }
  }

} // namespace

ANDROMEDA_TEST(everyHeldCopyEndsOnceAndOnlyItsOwnAllowSetsIt) {
  for (uint32_t seed = 0; seed < 200; ++seed) {
    run(seed);
  }
}

int main() { return RUN_TESTS(); }
