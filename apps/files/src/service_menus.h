#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// KDE ServiceMenus (FILES-UI-SPEC §16): .desktop files in kio/servicemenus and andromeda-files/servicemenus under
// the user and system data dirs. Each [Desktop Action] whose MimeType covers every selected item is an "Actions ›"
// row in the item menu.
namespace service_menus {
  struct Action {
    std::string name;
    std::string icon;
    std::string exec;    // the Exec line, field codes not expanded
    std::string submenu; // X-KDE-Submenu, empty = top level
  };

  // The actions for these items, in file then action order; files are read on each call (a menu opens rarely).
  [[nodiscard]] std::vector<Action> forItems(const std::vector<std::filesystem::path>& paths);
  // Expands %f %F %u %U and runs the command in `folder`; false when the line does not parse or spawn fails.
  bool run(const Action& action, const std::vector<std::filesystem::path>& paths, const std::filesystem::path& folder);

  // The user's own scripts: each executable file in scriptsFolder() is a row under Actions, a folder there a submenu.
  struct Script {
    std::string name; // the file's, without its ending
    std::filesystem::path path;
    std::string submenu; // the folder's name, empty = top level
  };
  [[nodiscard]] std::filesystem::path scriptsFolder(); // may not exist yet
  [[nodiscard]] std::vector<Script> scripts();         // by name, the ones in folders last
  // Runs the script in `folder` with the items as its arguments. Scripts written for GNOME Files find them in the
  // variables they know. `ended` runs on the main thread with the exit code (-1 = a signal); false = it did not start.
  bool runScript(const Script& script, const std::vector<std::filesystem::path>& paths, const std::filesystem::path& folder,
                 std::function<void(int code)> ended);
} // namespace service_menus
