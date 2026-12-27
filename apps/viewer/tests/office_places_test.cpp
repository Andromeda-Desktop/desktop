#include "office_places.h"

#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace viewer;

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "failed: %s\n", what);
      std::exit(1);
    }
  }

  struct Told {
    std::uint32_t why = 1;
    std::uint32_t page = 0;
    std::uint32_t last = 0;
    float area[4] = {10.0F, 20.0F, 30.0F, 40.0F};
  };

  std::vector<std::uint8_t> bytes(const std::vector<Told>& told) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(told.data());
    return {p, p + told.size() * sizeof(Told)};
  }

  bool refused(const Told& told) { return !readOfficePlaces(bytes({told}), 1, 5); }
} // namespace

int main() {
  const auto two = bytes({{.why = 1, .page = 1, .last = 4}, {.why = 5, .page = 3, .last = 3}});
  const auto places = readOfficePlaces(two, 2, 5);
  check(places && places->size() == 2, "two places");
  check((*places)[0].why == OfficePlace::Why::Scan && (*places)[0].page == 1 && (*places)[0].last == 4, "pages in a row");
  check((*places)[1].why == OfficePlace::Why::Lost && (*places)[1].area.x1 == 30.0F, "what it says and where");
  check(readOfficePlaces({}, 0, 5) && readOfficePlaces({}, 0, 5)->empty(), "none is fine");

  // The helper reads files of strangers: what it says is looked at before it is used.
  check(!readOfficePlaces(two, 3, 5) && !readOfficePlaces(two, 1, 5), "another count");
  check(!readOfficePlaces(std::span(two).first(55), 2, 5), "cut off");
  check(refused({.why = 0}) && refused({.why = 6}), "a reason there is not");
  check(refused({.page = 5, .last = 5}) && refused({.page = 2, .last = 1}), "a page there is not");
  check(refused({.area = {30.0F, 20.0F, 10.0F, 40.0F}}), "inside out");
  check(refused({.area = {10.0F, 20.0F, std::numeric_limits<float>::quiet_NaN(), 40.0F}}), "nowhere");
}
