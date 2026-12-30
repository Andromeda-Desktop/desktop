#include "tests/test_main.h"
#include "ui/files/path_fold.h"

#include <cstdio>

TEST_MAIN(path_fold) {
  int failed = 0;
  const auto check = [&failed](const char* what, std::size_t got, std::size_t want) {
    if (got != want) {
      std::fprintf(stderr, "%s: first shown %zu, want %zu\n", what, got, want);
      ++failed;
    }
  };
  // Home > Work > Andromeda > docs: 60 + 50 + 90 + 40 with 20 px chevrons = 300.
  const std::vector<float> path{60.0F, 50.0F, 90.0F, 40.0F};
  const auto first = [&path](float width) { return path_fold::firstShown(path, 20.0F, 24.0F, width); };
  check("the whole path fits", first(300.0F), 0);
  // "… > Work > Andromeda > docs" = 24 + 20 + 50 + 20 + 90 + 20 + 40 = 264.
  check("home folds", first(299.0F), 1);
  check("home folds, exactly", first(264.0F), 1);
  check("two parts fold", first(263.0F), 2);
  // "… > docs" = 24 + 20 + 40 = 84.
  check("only the folder is left", first(84.0F), 3);
  check("too narrow even for that: it ellipsizes", first(10.0F), 3);
  check("one part never folds", path_fold::firstShown({500.0F}, 20.0F, 24.0F, 100.0F), 0);
  check("no parts", path_fold::firstShown({}, 20.0F, 24.0F, 100.0F), 0);
  return failed;
}
