#include "shell/dock/dock_preview.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string_view>
#include <vector>

namespace {
  struct Window {
    std::string_view identifier;
    int handle = 0;
    int extHandle = 0;
    unsigned int order = 0;
    std::string_view title;
  };
  using shell::dock::PreviewAction;
  using shell::dock::previewAction;
}

TEST_MAIN(dock_preview) {
  const std::vector<Window> old{{"editor|untitled", 1, 0, 10, "untitled"}};
  const std::vector<Window> empty;
  const std::vector<Window> other{{"editor|untitled", 2, 0, 11, "untitled"}};
  const std::vector<Window> titled{{"editor|untitled", 1, 0, 10, "file.cpp"}};
  TEST_CHECK(previewAction(true, true, &old, old) == PreviewAction::Keep);
  TEST_CHECK(previewAction(true, false, &old, old) == PreviewAction::Show); // same app, other dock
  TEST_CHECK(previewAction(true, true, &old, empty) == PreviewAction::Close); // disappeared
  TEST_CHECK(previewAction(false, true, &old, old) == PreviewAction::Close); // removed output or popup parent
  TEST_CHECK(previewAction(true, true, &old, other) == PreviewAction::Show); // repeated title, different window
  TEST_CHECK(previewAction(true, true, &old, titled) == PreviewAction::Show);
  TEST_CHECK(previewAction(true, false, static_cast<const std::vector<Window>*>(nullptr), old) == PreviewAction::Show);
  return 0;
}
