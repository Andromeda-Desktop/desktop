#include "shell/lockscreen/password_pause.h"

#include "tests/test_check.h"
#include "tests/test_main.h"

TEST_MAIN(password_pause) {
  using namespace std::chrono_literals;
  PasswordPause pause;
  TEST_CHECK(pause.left(5s) == 0s);
  pause.rejected(10s, 1);
  TEST_CHECK(pause.left(10s) == 30s);
  TEST_CHECK(pause.left(39500ms) == 1s);
  TEST_CHECK(pause.left(40s) == 0s);
  pause.rejected(40s, 2);
  TEST_CHECK(pause.left(40s) == 60s);
  pause.rejected(100s, 40);
  TEST_CHECK(pause.left(100s) == PasswordPause::kLongest);
  pause.clear();
  TEST_CHECK(pause.left(100s) == 0s);
  return 0;
}
