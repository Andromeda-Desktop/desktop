// App menu commands for the launcher: only visible, enabled leaves, with the menus above them as the path.
#include "dbus/appmenu/dbus_menu_client.h"
#include "launcher/menu_provider.h"
#include "tests/test_main.h"

#include <iostream>

namespace {

  bool check(bool condition, const char* message) {
    if (!condition) {
      std::cerr << "FAIL: " << message << '\n';
    }
    return condition;
  }

  DbusMenuNode item(std::int32_t id, std::string label, std::vector<DbusMenuNode> children = {}) {
    DbusMenuNode node;
    node.id = id;
    node.label = std::move(label);
    node.children = std::move(children);
    return node;
  }

} // namespace

TEST_MAIN(menu_provider) {
  bool ok = true;
  DbusMenuNode separator = item(5, "");
  separator.separator = true;
  DbusMenuNode disabled = item(6, "Paste");
  disabled.enabled = false;
  DbusMenuNode hidden = item(7, "Debug");
  hidden.visible = false;
  DbusMenuNode find = item(9, "Find");
  find.shortcut = "Ctrl+F";
  const DbusMenuNode root = item(
      0, "",
      {item(1, "Edit", {item(2, "Copy"), separator, disabled, hidden, item(8, "Find", {find, item(10, "Replace")})}),
       item(11, "View", {})}
  );

  const std::vector<AppMenuCommand> commands = flattenAppMenu(root);
  ok &= check(commands.size() == 3, "copy, find and replace; an unloaded top-level menu is no command");
  ok &= check(!commands.empty() && commands[0].id == 2 && commands[0].path == "Edit", "Copy sits under Edit");
  ok &= check(
      commands.size() > 1 && commands[1].id == 9 && commands[1].path == "Edit › Find" && commands[1].shortcut == "Ctrl+F",
      "a submenu leaf carries the full path and its shortcut"
  );
  ok &= check(commands.size() > 2 && commands[2].id == 10, "Replace follows Find");
  for (const AppMenuCommand& command : commands) {
    ok &= check(command.id != 5 && command.id != 6 && command.id != 7, "no separator, disabled or hidden item");
  }
  return ok ? 0 : 1;
}
