#include "output/display_layouts.h"

#include "check.h"

#include <string>
#include <vector>

using andromeda::DisplayLayouts;
using andromeda::distinctOutputNames;
using andromeda::SavedMode;
using andromeda::SavedOutput;

namespace {
  SavedOutput at(std::string name, int x, int y, bool enabled = true) {
    SavedOutput output;
    output.name = std::move(name);
    output.enabled = enabled;
    output.position = std::array{x, y};
    return output;
  }

  int xOf(const std::vector<SavedOutput>* layout, const std::string& name) {
    if (layout == nullptr) {
      return -1;
    }
    for (const SavedOutput& output : *layout) {
      if (output.name == name) {
        return (*output.position)[0];
      }
    }
    return -1;
  }
} // namespace

ANDROMEDA_TEST(aLayoutBelongsToExactlyItsSet) {
  DisplayLayouts layouts;
  layouts.remember({at("Laptop", 0, 0), at("Dell A", 1920, 0)});
  layouts.remember({at("Laptop", 0, 0, false), at("Dell B", 0, 0)});
  CHECK_EQ(xOf(layouts.find({"Dell A", "Laptop"}), "Dell A"), 1920);
  CHECK_EQ(xOf(layouts.find({"Laptop", "Dell B"}), "Dell B"), 0);
  CHECK(layouts.find({"Laptop"}) == nullptr);
  CHECK(layouts.find({"Laptop", "Dell A", "Dell B"}) == nullptr);
}

ANDROMEDA_TEST(rememberReplacesTheSameSet) {
  DisplayLayouts layouts;
  layouts.remember({at("A", 0, 0), at("B", 1920, 0)});
  layouts.remember({at("B", 0, 0), at("A", 2560, 0)});
  CHECK_EQ(layouts.size(), size_t{1});
  CHECK_EQ(xOf(layouts.find({"A", "B"}), "A"), 2560);
}

ANDROMEDA_TEST(theOldestLayoutDropsPastTheCap) {
  DisplayLayouts layouts;
  for (size_t i = 0; i <= DisplayLayouts::kMaxLayouts; ++i) {
    layouts.remember({at("Laptop", 0, 0), at("Monitor " + std::to_string(i), 1920, 0)});
  }
  CHECK_EQ(layouts.size(), DisplayLayouts::kMaxLayouts);
  CHECK(layouts.find({"Laptop", "Monitor 0"}) == nullptr);
  CHECK(layouts.find({"Laptop", "Monitor 1"}) != nullptr);
}

ANDROMEDA_TEST(serializeRoundTrips) {
  DisplayLayouts layouts;
  SavedOutput full = at("Dell U2720Q ABC", -1920, 40);
  full.mode = SavedMode{3840, 2160, 59997};
  full.scale = 1.5;
  full.transform = 1;
  full.adaptiveSync = true;
  layouts.remember({full, at("Laptop", 0, 0, false)});
  const auto parsed = DisplayLayouts::parse(layouts.serialize());
  CHECK(parsed.has_value());
  const std::vector<SavedOutput>* layout = parsed ? parsed->find({"Laptop", "Dell U2720Q ABC"}) : nullptr;
  CHECK(layout != nullptr && (*layout)[0] == full);
  CHECK(layout != nullptr && (*layout)[1] == at("Laptop", 0, 0, false));
}

ANDROMEDA_TEST(damagedFilesReadAsNothing) {
  CHECK(DisplayLayouts::parse("").has_value());
  CHECK(!DisplayLayouts::parse("{").has_value());
  CHECK(!DisplayLayouts::parse(R"({"version":2,"layouts":[]})").has_value());
  CHECK(!DisplayLayouts::parse(R"({"version":1,"layouts":[{"outputs":[{"name":"A","position":[1]}]}]})").has_value());
  CHECK(!DisplayLayouts::parse(R"({"version":1,"layouts":[{"outputs":[{"name":"A"},{"name":"A"}]}]})").has_value());
}

ANDROMEDA_TEST(identicalMonitorsHaveNoLayout) {
  CHECK(distinctOutputNames(std::vector<std::string>{"A", "B"}));
  CHECK(!distinctOutputNames(std::vector<std::string>{"Dell", "Laptop", "Dell"}));
}

int main() { return RUN_TESTS(); }
