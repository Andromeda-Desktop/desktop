// How the window's width sets the first screen and a page's column.
#include "shell/settings/settings_selection_style.h"
#include "tests/test_check.h"

namespace {

  using settings::metrics::HomeLayout;
  using settings::metrics::homeLayoutFor;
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

  void theFirstScreenTurnsIntoAListInANarrowWindow() {
    TEST_CHECK(homeLayoutFor(1152.0F) == HomeLayout::Columns && homeWidthFor(1152.0F) == 1088.0F);
    TEST_CHECK(homeLayoutFor(1000.0F) == HomeLayout::NarrowColumns && homeWidthFor(1000.0F) == 936.0F);
    TEST_CHECK(homeLayoutFor(600.0F) == HomeLayout::List && homeWidthFor(600.0F) == 536.0F);
    TEST_CHECK(homeWidthFor(5120.0F) == 1240.0F);
  }

} // namespace

int main() {
  aPageIsOneColumnThatKeepsItsWidthBesideTheSidebar();
  theFirstScreenTurnsIntoAListInANarrowWindow();
  return 0;
}
