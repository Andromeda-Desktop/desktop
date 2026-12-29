#include "shell_link/action_grants.h"

#include "check.h"

#include <cstdint>
#include <iterator>
#include <map>
#include <random>
#include <vector>

using andromeda::ActionGrants;

namespace {

  // The reference: every grant ever issued, with its owner, issue time and whether it is spent. A grant is
  // spent once taken, once its owner dropped, or once kMaxOpen newer grants are open.
  struct Model {
    struct Entry {
      const void* owner = nullptr;
      std::uint64_t issuedMs = 0;
      bool spent = false;
    };
    std::map<std::uint32_t, Entry> grants;
    std::vector<std::uint32_t> order; // issue order of unspent grants

    void spend(std::uint32_t id) {
      grants[id].spent = true;
      std::erase(order, id);
    }
  };

} // namespace

ANDROMEDA_TEST(aGrantNamesOneTokenForItsOwnerWithinItsLifetime) {
  const int owners[2]{};
  for (unsigned seed = 1; seed <= 200; ++seed) {
    std::mt19937 rng(seed);
    ActionGrants grants;
    Model model;
    std::uint64_t now = 1'000;
    for (int step = 0; step < 120; ++step) {
      now += std::uniform_int_distribution<std::uint64_t>(0, 9'000)(rng);
      const void* owner = &owners[rng() % 2];
      switch (rng() % 4) {
      case 0: {
        const std::uint32_t id = grants.issue(owner, now);
        CHECK(id != 0);
        CHECK(!model.grants.contains(id));
        model.grants[id] = {.owner = owner, .issuedMs = now};
        model.order.push_back(id);
        if (model.order.size() > ActionGrants::kMaxOpen) {
          model.spend(model.order.front());
        }
        break;
      }
      case 1:
      case 2: {
        // A known id half the time, else one never issued.
        std::uint32_t id = static_cast<std::uint32_t>(rng());
        if (!model.grants.empty() && rng() % 2 == 0) {
          auto it = model.grants.begin();
          std::advance(it, static_cast<long>(rng() % model.grants.size()));
          id = it->first;
        }
        const auto it = model.grants.find(id);
        const bool want = it != model.grants.end() && !it->second.spent && it->second.owner == owner
            && now - it->second.issuedMs <= ActionGrants::kLifetimeMs;
        CHECK(grants.take(id, owner, now) == want);
        if (it != model.grants.end() && it->second.owner == owner) {
          model.spend(id);
        }
        break;
      }
      default:
        grants.drop(owner);
        for (auto& [id, entry] : model.grants) {
          if (entry.owner == owner && !entry.spent) {
            model.spend(id);
          }
        }
        break;
      }
      CHECK(grants.open() <= ActionGrants::kMaxOpen);
    }
  }
}

ANDROMEDA_TEST(anotherOwnerCannotSpendAGrant) {
  const int shell = 0;
  const int other = 0;
  ActionGrants grants;
  const std::uint32_t id = grants.issue(&shell, 0);
  CHECK(!grants.take(id, &other, 1));
  CHECK(grants.take(id, &shell, 2));
  CHECK(!grants.take(id, &shell, 3));
}

int main() { return RUN_TESTS(); }
