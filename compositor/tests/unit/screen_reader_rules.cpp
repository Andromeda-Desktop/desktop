#include "input/screen_reader_rules.h"

#include "check.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <random>
#include <utility>
#include <vector>

using andromeda::ReaderAction;
using andromeda::ReaderEvent;
using andromeda::ReaderGrabs;
using andromeda::ReaderKey;
using andromeda::ReaderLife;
using andromeda::ReaderState;
using andromeda::ReaderVerdict;

namespace {

  constexpr uint32_t kWindow = 600;
  constexpr uint32_t kCaps = 0xffe5;   // XKB_KEY_Caps_Lock
  constexpr uint32_t kInsert = 0xff63; // XKB_KEY_Insert

  struct Keys {
    ReaderGrabs grabs;
    uint32_t now = 1000;

    ReaderVerdict send(uint32_t code, uint32_t keysym, bool pressed, uint32_t state = 0, bool locked = false,
                       bool reserved = false) {
      return grabs.key(
          {.source = 1, .code = code, .keysym = keysym, .state = state, .timeMs = now += 10, .pressed = pressed,
           .locked = locked, .reserved = reserved},
          kWindow
      );
    }
  };

  bool is(const ReaderVerdict& verdict, bool report, bool consume, bool updateState) {
    return verdict.report == report && verdict.consume == consume && verdict.updateState == updateState;
  }

  ANDROMEDA_TEST(grabs) {
    Keys keys;
    CHECK(is(keys.send(30, 'a', true), false, false, true));
    keys.send(30, 'a', false);

    keys.grabs.watch(true);
    CHECK(is(keys.send(30, 'a', true), true, false, true));
    CHECK(is(keys.send(30, 'a', false), true, false, true));

    keys.grabs.setGrabs({kInsert, kCaps}, {{.keysym = 'h', .state = 4}});
    CHECK(!keys.send(35, 'h', true).consume);
    keys.send(35, 'h', false);
    CHECK(is(keys.send(35, 'h', true, 4), true, true, true));
    CHECK(is(keys.send(35, 'h', false, 0), true, true, true));

    keys.grabs.grabAll(true);
    CHECK(keys.send(30, 'a', true).consume && keys.send(30, 'a', false).consume);
    CHECK(is(keys.send(59, 0x1008fe01, true, 12, false, true), true, false, true));
    keys.send(59, 0x1008fe01, false);
  }

  ANDROMEDA_TEST(readerModifier) {
    Keys keys;
    keys.grabs.setGrabs({kCaps}, {});

    CHECK(is(keys.send(58, kCaps, true), true, true, false));
    CHECK(keys.send(35, 'h', true).consume);
    CHECK(keys.send(35, 'h', false).consume);
    CHECK(is(keys.send(58, kCaps, false), true, true, false));
    CHECK(!keys.send(35, 'h', true).consume);
    keys.send(35, 'h', false);

    keys.send(58, kCaps, true);
    keys.send(58, kCaps, false);
    CHECK(is(keys.send(58, kCaps, true), true, false, true));
    CHECK(is(keys.send(35, 'h', true), false, false, true));
    keys.send(35, 'h', false);
    CHECK(is(keys.send(58, kCaps, false), true, false, true));
    CHECK(keys.send(58, kCaps, true).consume);
    keys.send(58, kCaps, false);

    keys.now += kWindow + 1;
    CHECK(keys.send(58, kCaps, true).consume);
    keys.send(58, kCaps, false);
    keys.send(30, 'a', true);
    keys.send(30, 'a', false);
    CHECK(keys.send(58, kCaps, true).consume);
    keys.now += kWindow + 1;
    keys.send(58, kCaps, false);
    CHECK(keys.send(58, kCaps, true).consume);
    keys.send(58, kCaps, false);
  }

  ANDROMEDA_TEST(lockAndLoss) {
    Keys keys;
    keys.grabs.grabAll(true);
    CHECK(keys.send(30, 'a', true).consume);
    CHECK(is(keys.send(30, 'a', false, 0, true), false, true, true));
    CHECK(is(keys.send(31, 's', true, 0, true), false, false, true));
    CHECK(is(keys.send(31, 's', false, 0, true), false, false, true));

    keys.send(30, 'a', true);
    keys.grabs.clear();
    CHECK(is(keys.send(30, 'a', false), false, true, true));
    CHECK(is(keys.send(30, 'a', true), false, false, true));

    keys.grabs.grabAll(true);
    keys.send(32, 'd', true);
    keys.grabs.forget(1);
    CHECK(is(keys.send(32, 'd', false), false, false, true));
  }

  ANDROMEDA_TEST(randomKeys) {
    constexpr std::array<uint32_t, 5> kSyms = {kCaps, kInsert, 'a', 'h', 'q'};
    for (uint32_t seed = 0; seed < 300; ++seed) {
      std::mt19937 rng(seed);
      Keys keys;
      std::map<uint32_t, ReaderVerdict> down;
      bool paired = true;
      bool quiet = true;
      for (int step = 0; step < 400; ++step) {
        const uint32_t choice = rng() % 100;
        const uint32_t code = rng() % kSyms.size();
        const bool locked = rng() % 8 == 0;
        keys.now += rng() % 800;
        if (choice < 3) {
          keys.grabs.clear();
        } else if (choice < 8) {
          keys.grabs.watch(rng() % 2 == 0);
        } else if (choice < 13) {
          keys.grabs.grabAll(rng() % 2 == 0);
        } else if (choice < 18) {
          keys.grabs.setGrabs({kCaps, kInsert}, {{.keysym = 'q', .state = 0}});
        } else {
          const auto held = down.find(code);
          const bool pressed = held == down.end();
          const ReaderVerdict verdict = keys.send(code, kSyms[code], pressed, 0, locked);
          quiet = quiet && (!locked || (!verdict.report && (!pressed || !verdict.consume)));
          if (pressed) {
            down[code] = verdict;
          } else {
            paired = paired && verdict.consume == held->second.consume
                && verdict.updateState == held->second.updateState && (!verdict.report || held->second.report);
            down.erase(held);
          }
        }
      }
      CHECK(paired);
      CHECK(quiet);
    }
  }

  ANDROMEDA_TEST(life) {
    ReaderLife life;
    CHECK(life.advance(ReaderEvent::NameOwned, 0) == ReaderAction::None);
    CHECK(life.advance(ReaderEvent::Enabled, 0) == ReaderAction::OwnName);
    CHECK(life.advance(ReaderEvent::NameOwned, 0) == ReaderAction::Start);
    for (uint64_t at = 1000; at <= 3000; at += 1000) {
      CHECK(life.advance(ReaderEvent::Exited, at) == ReaderAction::Start);
    }
    CHECK(life.advance(ReaderEvent::Exited, 4000) == ReaderAction::GiveUp);
    CHECK(life.state() == ReaderState::Failed);
    CHECK(life.advance(ReaderEvent::Enabled, 4100) == ReaderAction::None);
    CHECK(life.advance(ReaderEvent::Disabled, 4200) == ReaderAction::None);
    CHECK(life.advance(ReaderEvent::Enabled, 4300) == ReaderAction::OwnName);
    CHECK(life.advance(ReaderEvent::NameOwned, 4300) == ReaderAction::Start);
    for (uint64_t at = 100'000; at < 700'000; at += 30'000) {
      CHECK(life.advance(ReaderEvent::Exited, at) == ReaderAction::Start);
    }
    CHECK(life.advance(ReaderEvent::Disabled, 700'000) == ReaderAction::Stop);
    CHECK(life.advance(ReaderEvent::Exited, 700'001) == ReaderAction::None);

    for (const ReaderEvent failure : {ReaderEvent::NotInstalled, ReaderEvent::NameTaken, ReaderEvent::SpawnFailed}) {
      ReaderLife other;
      (void)other.advance(ReaderEvent::Enabled, 0);
      CHECK(other.advance(failure, 0) == ReaderAction::GiveUp);
    }
  }

  ANDROMEDA_TEST(randomLife) {
    for (uint32_t seed = 0; seed < 500; ++seed) {
      std::mt19937 rng(seed);
      ReaderLife life;
      std::vector<uint64_t> starts;
      uint64_t now = 0;
      bool enabled = false;
      bool wanted = true;
      bool budget = true;
      for (int step = 0; step < 200; ++step) {
        const auto event = static_cast<ReaderEvent>(rng() % 8);
        const ReaderState before = life.state();
        now += rng() % 20'000;
        const ReaderAction action = life.advance(event, now);
        enabled = event == ReaderEvent::Enabled || (enabled && event != ReaderEvent::Disabled);
        if (event == ReaderEvent::Disabled) {
          starts.clear();
        }
        if (action == ReaderAction::Start || action == ReaderAction::OwnName) {
          wanted = wanted && enabled && before != ReaderState::Failed;
        }
        if (action == ReaderAction::Start && event == ReaderEvent::Exited) {
          starts.push_back(now);
          budget = budget && std::ranges::count_if(starts, [now](uint64_t at) {
                                return now - at < ReaderLife::kRestartWindowMs;
                              }) <= static_cast<std::ptrdiff_t>(ReaderLife::kRestarts);
        }
        wanted = wanted && (enabled || life.state() == ReaderState::Off);
      }
      CHECK(wanted);
      CHECK(budget);
    }
  }

} // namespace

int main() { return RUN_TESTS(); }
