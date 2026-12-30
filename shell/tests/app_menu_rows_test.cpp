// An app's menus as rows of the dock's right-click menu: ids of their own, and the app hears its own ids.

#include "shell/bar/widgets/app_menu_rows.h"

#include "tests/test_check.h"
#include "tests/test_main.h"

namespace {

  class FakeMenus : public AppMenuSource {
  public:
    DbusMenuNode tree;
    bool answered = true;
    bool onOpen = false;
    std::vector<std::int32_t> asked;
    std::vector<std::int32_t> shut;
    std::vector<std::int32_t> picked;

    [[nodiscard]] const DbusMenuNode& root() const noexcept override { return tree; }
    [[nodiscard]] bool loaded() const noexcept override { return answered; }
    [[nodiscard]] bool fillsOnOpen() const noexcept override { return onOpen; }
    void prepare(const DbusMenuNode& menu, Ready ready) override {
      asked.push_back(menu.id);
      ready(DbusMenuNode{.id = menu.id, .children = {{.id = 71, .label = "Now"}, {.id = 3, .label = "Quit"}}});
    }
    void closed(std::int32_t id) override { shut.push_back(id); }
    void activate(std::int32_t id) override { picked.push_back(id); }
  };

} // namespace

TEST_MAIN(app_menu_rows) {
  auto app = std::make_shared<FakeMenus>();
  // The app's ids are the ones the dock's rows use too: 0 (a desktop action), -1 (close), and a very large one.
  app->tree.children = {
      {.id = -1, .label = "File", .children = {{.id = 0, .label = "New"}, {.id = 9, .visible = false}, {.id = 3, .label = "Quit"}}},
      {.id = 40, .separator = true},
      {.id = 41, .label = ""},
      {.id = 42, .label = "Hidden", .visible = false},
      {.id = 2'147'483'647, .label = "Help", .submenu = true},
  };

  AppMenuRows menus(app);
  app->answered = false;
  TEST_CHECK(menus.rows().empty());
  app->answered = true;

  const auto rows = menus.rows();
  TEST_CHECK(rows.size() == 2 && rows[0].label == "File" && rows[1].label == "Help");
  TEST_CHECK(rows[0].hasSubmenu && rows[1].hasSubmenu);
  TEST_CHECK(rows[0].children.size() == 2);
  for (const auto& row : {rows[0], rows[1], rows[0].children[0], rows[0].children[1]}) {
    TEST_CHECK(AppMenuRows::owns(row.id));
  }
  TEST_CHECK(!AppMenuRows::owns(0) && !AppMenuRows::owns(-1) && !AppMenuRows::owns(-100));

  menus.activate(rows[0].children[0].id);
  menus.activate(rows[1].id);
  menus.activate(-1);                          // the dock's own Close
  menus.activate(AppMenuRows::kFirstId + 500); // no such row
  TEST_CHECK((app->picked == std::vector<std::int32_t>{0, 2'147'483'647}));

  // Read again, a row keeps its id.
  TEST_CHECK(menus.rows()[1].id == rows[1].id);

  // An app that fills its menus in as they open.
  TEST_CHECK(!menus.loadsSubmenus());
  app->onOpen = true;
  TEST_CHECK(menus.loadsSubmenus());
  std::vector<ContextMenuControlEntry> help;
  menus.loadSubmenu(rows[1].id, [&](std::vector<ContextMenuControlEntry> children) { help = std::move(children); });
  menus.closed(rows[1].id);
  TEST_CHECK((app->asked == std::vector<std::int32_t>{2'147'483'647}) && app->shut == app->asked);
  TEST_CHECK(help.size() == 2 && help[1].id == rows[0].children[1].id);
  menus.activate(help[0].id);
  TEST_CHECK(app->picked.back() == 71);
  bool nothing = false;
  menus.loadSubmenu(-1, [&](std::vector<ContextMenuControlEntry> children) { nothing = children.empty(); });
  TEST_CHECK(nothing);
  return 0;
}
