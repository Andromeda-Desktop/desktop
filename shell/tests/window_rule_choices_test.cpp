// "Always for <app>" in the window menu and the sizes in Settings: what each writes, when it is chosen, and what it
// lets go of.

#include "system/window_rule_choices.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

TEST_MAIN(window_rule_choices) {
  using shell::window_menu::Always;
  using shell::window_menu::chosen;
  using shell::window_menu::toggled;
  using shell::window_menu::WindowNow;

  const WindowNow now{.workspace = 2, .width = 640, .height = 480, .x = 20, .y = 30};
  const WindowRuleSettings none;
  for (const Always row : {Always::Workspace, Always::Size, Always::Place, Always::Float, Always::OnTop}) {
    TEST_CHECK(!chosen(none, row, now));
    const WindowRuleSettings set = toggled(none, row, now);
    TEST_CHECK(chosen(set, row, now));
    TEST_CHECK(!chosen(toggled(set, row, now), row, now));
  }

  // A workspace says nothing about floating; a size, a place and staying on top only hold for a floating window.
  TEST_CHECK(toggled(none, Always::Workspace, now) == (WindowRuleSettings{.workspace = 2}));
  TEST_CHECK(toggled(none, Always::Size, now) == (WindowRuleSettings{.floating = true, .width = 640, .height = 480}));
  TEST_CHECK(toggled(none, Always::OnTop, now) == (WindowRuleSettings{.floating = true, .pinned = true}));

  // Rows add up, and letting the window tile again drops what only a floating one has.
  WindowRuleSettings all =
      toggled(toggled(toggled(none, Always::Workspace, now), Always::Size, now), Always::Place, now);
  all = toggled(all, Always::OnTop, now);
  TEST_CHECK(all.position == (WindowRuleSettings::Position{.x = 20, .y = 30}));
  TEST_CHECK(toggled(all, Always::Float, now) == (WindowRuleSettings{.workspace = 2}));
  TEST_CHECK(toggled(toggled(none, Always::Workspace, now), Always::Workspace, now).empty());

  // Another size or workspace than the one that was set is a new choice, not a tick to clear.
  const WindowNow later{.workspace = 3, .width = 800, .height = 600};
  TEST_CHECK(!chosen(all, Always::Size, later));
  TEST_CHECK(toggled(all, Always::Size, later).width == 800);
  TEST_CHECK(toggled(all, Always::Workspace, later).workspace == 3);

  // By name where the workspace has one, and with the display where there are several.
  const WindowNow mail{.workspace = 1, .workspaceName = "Mail", .output = "DP-1"};
  const WindowRuleSettings named = toggled(all, Always::Workspace, mail);
  TEST_CHECK(!named.workspace && named.workspaceName == "Mail" && named.output == "DP-1");
  TEST_CHECK(chosen(named, Always::Workspace, mail));
  TEST_CHECK(!chosen(named, Always::Workspace, now));
  // Opacity and the rest of what Settings set stay as they are.
  TEST_CHECK(toggled({.opacity = 0.9}, Always::Float, now).opacity == 0.9);

  // One size at a time, and only a floating window has one of its own.
  using shell::window_menu::Size;
  using shell::window_menu::sizeOf;
  using shell::window_menu::withSize;
  TEST_CHECK(sizeOf(none) == Size::AppDecides);
  WindowRuleSettings sized = named;
  for (const Size size : {Size::Own, Size::FullScreen, Size::FillsSpace, Size::Own, Size::AppDecides}) {
    sized = withSize(sized, size, 380, 560);
    TEST_CHECK(sizeOf(sized) == size);
    TEST_CHECK(sized.width.has_value() == (size == Size::Own));
    TEST_CHECK(sized.workspaceName == "Mail" && sized.pinned == true);
  }
  TEST_CHECK(withSize(none, Size::Own, 380, 560) == (WindowRuleSettings{.floating = true, .width = 380, .height = 560}));
  return 0;
}
