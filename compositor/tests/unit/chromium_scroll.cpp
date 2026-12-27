#include "input/chromium_scroll.h"

#include "check.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <string_view>
#include <unistd.h>

using namespace andromeda;
using namespace std::string_view_literals;
using Feature = ChromiumBuild::Feature;

namespace {

  // This test program stands in for a Chromium: its version and base::Feature objects, in both layouts there have been.
  struct NumberFeature {
    const char* name;
    std::uint32_t enabled;
  };
  struct PointerFeature {
    const char* name;
    const void* state;
  };
  alignas(8) constexpr std::uint64_t kState[2] = {};

} // namespace

// Global and used, or the compiler drops them.
extern const char* const standInVersion;
extern const NumberFeature standInNumbers[2];
extern const PointerFeature standInPointers[2];
[[gnu::used]] const char* const standInVersion = "Chrome/142.0.7444.59";
[[gnu::used]] const NumberFeature standInNumbers[2] = {{"StandInNumberOff", 0}, {"StandInNumberOn", 1}};
[[gnu::used]] const PointerFeature standInPointers[2] = {
    {"StandInPointerOff", kState}, {"StandInPointerOn", reinterpret_cast<const char*>(kState) + 1}
};

namespace {

  ReadAt fileReader(int fd) {
    return [fd](std::uint64_t offset, std::span<char> into) {
      const ssize_t got = pread(fd, into.data(), into.size(), static_cast<off_t>(offset));
      return got > 0 ? static_cast<std::size_t>(got) : std::size_t{0};
    };
  }

  std::optional<ChromiumBuild> readFile(const char* path, std::string_view feature) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    const auto build = readChromiumBuild(fileReader(fd), feature);
    close(fd);
    return build;
  }

  template <typename T> void put(std::string& out, T value) {
    out.append(reinterpret_cast<const char*>(&value), sizeof(value));
  }
  void putString(std::string& out, std::string_view text) {
    put(out, static_cast<std::uint32_t>(text.size()));
    out += text;
    out.resize((out.size() + 3) & ~std::size_t{3});
  }
  // The memory of base::FieldTrialList with one feature in it, and its trial's number.
  std::string fieldTrials(std::string_view feature, std::uint32_t override, std::string_view number = {}) {
    std::string pickle;
    putString(pickle, feature);
    putString(pickle, "Study");
    std::string memory;
    put(memory, std::uint32_t{0x408305DC});
    memory.resize(96);
    memory += "FieldTrialAllocator\0"sv;
    memory.resize(128);
    put(memory, override);
    put(memory, std::uint32_t{0});
    put(memory, std::uint64_t{pickle.size() + 4});
    put(memory, static_cast<std::uint32_t>(pickle.size()));
    memory += pickle;
    if (!number.empty()) {
      putString(memory, "scroll_scaling_factor");
      putString(memory, number);
    }
    memory.resize(65536);
    return memory;
  }

  bool near(double a, double b) { return std::abs(a - b) < 1e-9; }
  constexpr double kFrom12 = 2.5 / 12.0;

} // namespace

ANDROMEDA_TEST(theProgramFileNamesItsVersionAndTheFeaturesDefault) {
  CHECK((readFile("/proc/self/exe", "StandInNumberOff") == ChromiumBuild{.major = 142, .feature = Feature::Off}));
  CHECK((readFile("/proc/self/exe", "StandInNumberOn") == ChromiumBuild{.major = 142, .feature = Feature::On}));
  CHECK((readFile("/proc/self/exe", "StandInPointerOff") == ChromiumBuild{.major = 142, .feature = Feature::Off}));
  CHECK((readFile("/proc/self/exe", "StandInPointerOn") == ChromiumBuild{.major = 142, .feature = Feature::On}));
  const std::string absent = std::string("StandIn") + (std::getenv("PATH") != nullptr ? "Absent" : "Missing");
  CHECK((readFile("/proc/self/exe", absent) == ChromiumBuild{.major = 142, .feature = Feature::Absent}));
}

ANDROMEDA_TEST(otherFilesAreNoChromium) {
  CHECK(!readFile("/bin/sh", kChromiumScrollFeature).has_value());
  CHECK(!readFile("/proc/self/cmdline", kChromiumScrollFeature).has_value());
  CHECK(!readChromiumBuild([](std::uint64_t, std::span<char>) { return std::size_t{0}; }).has_value());
  // A cut file: headers that point past its end.
  const int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
  const ReadAt whole = fileReader(fd);
  CHECK(!readChromiumBuild([&](std::uint64_t offset, std::span<char> into) {
           return offset + into.size() > 4096 ? std::size_t{0} : whole(offset, into);
         }).has_value());
  close(fd);
}

ANDROMEDA_TEST(theCommandLineTurnsTheFeatureOnOrOff) {
  const auto choice = [](std::string_view text) { return chromiumFeatureInCommandLine(text); };
  CHECK(!choice("chrome\0--enable-features=Other,WaylandUnscaledTouchpadScrollingToo\0"sv));
  CHECK(
      (choice("chrome\0--enable-features=A,WaylandUnscaledTouchpadScrolling\0"sv) == ChromiumFeatureChoice{.on = true})
  );
  CHECK(
      (choice("chrome\0--enable-features=WaylandUnscaledTouchpadScrolling:scroll_scaling_factor/4,B\0"sv)
       == ChromiumFeatureChoice{.on = true, .pixelsPerUnit = 4.0})
  );
  CHECK(
      choice(
          "chrome\0--enable-features=WaylandUnscaledTouchpadScrolling<Study\0"
          "--disable-features=WaylandUnscaledTouchpadScrolling"sv
      )
      == ChromiumFeatureChoice{.on = false}
  );
}

ANDROMEDA_TEST(theFieldTrialMemoryTurnsTheFeatureOnOrOff) {
  const auto choice = [](const std::string& memory) { return chromiumFeatureInFieldTrials(memory); };
  CHECK((choice(fieldTrials(kChromiumScrollFeature, 2)) == ChromiumFeatureChoice{.on = true}));
  CHECK(
      (choice(fieldTrials(kChromiumScrollFeature, 2, "2.0")) == ChromiumFeatureChoice{.on = true, .pixelsPerUnit = 2.0})
  );
  CHECK((choice(fieldTrials(kChromiumScrollFeature, 1)) == ChromiumFeatureChoice{.on = false}));
  CHECK(!choice(fieldTrials("SomethingElse", 2)));
  CHECK(!choice(fieldTrials("WaylandUnscaledTouchpadScrollingToo", 2)));
  std::string other = fieldTrials(kChromiumScrollFeature, 2);
  other[0] = 'x';
  CHECK(!choice(other));
  // Memory that is cut anywhere is read without leaving it.
  const std::string whole = fieldTrials(kChromiumScrollFeature, 2, "2.0");
  for (std::size_t size = 0; size < 400; ++size) {
    (void)chromiumFeatureInFieldTrials(std::string_view(whole).substr(0, size));
  }
}

ANDROMEDA_TEST(everyChromiumMovesAsFarAsAndromedasApps) {
  const auto wayland = [](ChromiumBuild build, std::optional<ChromiumFeatureChoice> choice = {}) {
    return chromiumFingerScrollScale(build, choice).wayland;
  };
  CHECK(near(wayland({.major = 138}), kFrom12));
  CHECK(near(wayland({.major = 144}), kFrom12));
  // It was sold with both speeds.
  CHECK(near(wayland({.major = 143}), 1.0));
  // The feature is gone again, so its number holds for all.
  CHECK(near(wayland({.major = 170}), 1.0));
  CHECK(near(wayland({.major = 0}), 1.0));

  CHECK(near(wayland({.major = 156, .feature = Feature::Off}), kFrom12));
  CHECK(near(wayland({.major = 156, .feature = Feature::Off}, ChromiumFeatureChoice{.on = true}), 1.0));
  // The field trial tries 2 and 3 pixels too.
  CHECK(near(
      wayland({.major = 156, .feature = Feature::Off}, ChromiumFeatureChoice{.on = true, .pixelsPerUnit = 2.0}), 1.25
  ));
  CHECK(near(wayland({.major = 165, .feature = Feature::On}), 1.0));
  CHECK(near(wayland({.major = 165, .feature = Feature::On}, ChromiumFeatureChoice{.on = false}), kFrom12));
  CHECK(near(wayland({.major = 165, .feature = Feature::Unknown}), 1.0));
  // On X11 there is one path in all of them.
  CHECK(near(chromiumFingerScrollScale({.major = 143}, {}).x11, kFrom12));
  CHECK(near(chromiumFingerScrollScale({.major = 165, .feature = Feature::On}, {}).x11, kFrom12));
}

ANDROMEDA_TEST(slowScrollingLosesNoDistance) {
  for (const bool pixels : {false, true}) {
    for (const double step : {0.02, 0.11, 0.7, 3.3}) {
      for (const double direction : {1.0, -1.0}) {
        FingerScrollRemainder remainder;
        double sent = 0;
        double moved = 0;
        for (int i = 0; i < 1000; ++i) {
          const double delta = remainder.take(direction * step * kFrom12, pixels);
          sent += delta;
          // What Chromium makes of it: wl_fixed_t, times 12, cut to whole pixels on X11.
          const double received = std::round(delta * 256.0) / 256.0 * 12.0;
          CHECK(near(delta * 256.0, std::round(delta * 256.0)));
          moved += pixels ? std::trunc(received) : received;
        }
        const double wanted = direction * step * 2.5 * 1000;
        CHECK(std::abs(moved - wanted) < 1.01);
        CHECK(sent * direction > 0);
      }
    }
  }
}

ANDROMEDA_TEST(aTurnDoesNotWaitForTheRestOfTheOtherDirection) {
  FingerScrollRemainder remainder;
  CHECK(remainder.take(0.9 / 12.0, true) == 0.0);
  CHECK(remainder.take(-1.0 / 12.0, true) < 0.0);
}

int main() { return RUN_TESTS(); }
