// How the window's width sets the list of pages and a page's column.
#include "shell/settings/settings_selection_style.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

namespace {

  using settings::metrics::homeWidthFor;
  using settings::metrics::kSidebarBreak;
  using settings::metrics::pageColumnFor;

  void aPageIsOneColumnThatKeepsItsWidthBesideTheSidebar() {
    // The window opens 1160 wide.
    TEST_CHECK(pageColumnFor(1160.0F, true) == 792.0F);
    TEST_CHECK(pageColumnFor(5120.0F, true) == 840.0F && pageColumnFor(5120.0F, false) == 840.0F);
    TEST_CHECK(pageColumnFor(kSidebarBreak, true) >= 540.0F);
    TEST_CHECK(pageColumnFor(600.0F, false) == 552.0F);
  }

  void theListOfPagesFitsANarrowWindow() {
    TEST_CHECK(homeWidthFor(600.0F) == 536.0F);
    TEST_CHECK(homeWidthFor(900.0F) == 560.0F);
  }

} // namespace

TEST_MAIN(settings_layout) {
  aPageIsOneColumnThatKeepsItsWidthBesideTheSidebar();
  theListOfPagesFitsANarrowWindow();
  return 0;
}
