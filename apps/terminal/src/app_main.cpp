#include "app/app_main.h"
#include "settings_store.h"
#include "shell_integration.h"
#include "terminal_app.h"
#include "terminal_control.h"
#include "terminal_view.h"
#include "theme_cli.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

extern char** environ; // POSIX: no header declares it on macOS

namespace {

  // Terminal options in the form other terminals and xdg-terminal-exec use, as DeskApp arguments:
  // -e CMD ARGS... runs CMD (the "exec" action, so a running instance gets it too); --working-directory DIR
  // starts there.
  std::vector<std::string> deskArgs(int argc, char* argv[]) {
    std::vector<std::string> out{argv[0]};
    std::string dir;
    for (int i = 1; i < argc; ++i) {
      const std::string_view arg = argv[i];
      if (arg.starts_with("--working-directory=")) {
        dir = arg.substr(std::string_view("--working-directory=").size());
      } else if (arg == "--working-directory" && i + 1 < argc) {
        dir = argv[++i];
      } else if (arg == "-e" && i + 1 < argc) {
        std::error_code ec;
        const std::filesystem::path cwd =
            std::filesystem::absolute(dir.empty() ? std::filesystem::current_path(ec) : std::filesystem::path(dir), ec);
        out.insert(out.end(), {std::string("--action=exec"), std::string("--"), cwd.string()});
        out.insert(out.end(), argv + i + 1, argv + argc);
        return out;
      } else {
        out.emplace_back(arg);
      }
    }
    if (!dir.empty()) {
      out.push_back(dir);
    }
    return out;
  }

  // For andromeda-ptyd, which starts a phone's New tab with no window: what the window gives a new session. Prints
  // tagged items, each ended by NUL: "argv <item>" and "shell-env <NAME=value>" (the shell launch), "env <NAME=value>"
  // (the base environment every session gets).
  int printDefaultLaunch() {
    DirectoryWatcher watcher;
    const term::SettingsStore store(watcher);
    const term::ShellLaunch launch = term::shellLaunch(store.shell());
    std::vector<std::string> items;
    for (const std::string& a : launch.argv) items.push_back("argv " + a);
    for (const std::string& kv : launch.env) items.push_back("shell-env " + kv);
    for (char** e = environ; *e != nullptr; ++e) items.push_back(std::string("env ") + *e);
    for (const std::string& kv : term::terminalEnv()) items.push_back("env " + kv);
    for (const std::string& item : items) {
      std::fwrite(item.c_str(), 1, item.size() + 1, stdout);
    }
    return std::fflush(stdout) == 0 ? 0 : 1;
  }

} // namespace

int desk_app_main(int argc, char* argv[]) {
  if (argc >= 2 && (std::string_view(argv[1]) == "--help" || std::string_view(argv[1]) == "-h")) {
    std::fputs(R"(usage: andromeda-terminal [options] [DIR]
       andromeda-terminal -e CMD [ARGS...]
       andromeda-terminal ctl <command>     control sessions of the running terminal
       andromeda-terminal theme <command>   make, check and apply themes (theme help)

Opens a window in the running terminal, or starts one.
  DIR                        start the new session in this folder
  -e CMD [ARGS...]           run CMD in a new session
  --working-directory DIR    the folder for -e or the new session
  -h, --help                 show this help
Settings: ~/.config/andromeda/terminal.toml (Preferences: Ctrl+,)
)",
               stdout);
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "default-launch") {
    return printDefaultLaunch();
  }
  if (const auto exit = term::runThemeCli(argc, argv)) {
    return *exit;
  }
  if (const auto exit = term::control::runCli(argc, argv)) {
    return *exit;
  }
  std::vector<std::string> args = deskArgs(argc, argv);
  std::vector<char*> raw;
  for (std::string& arg : args) {
    raw.push_back(arg.data());
  }
  raw.push_back(nullptr);
  if (const auto exit =
          DeskApp::forwardToRunning(term::TerminalApp::kAppId, static_cast<int>(args.size()), raw.data())) {
    return *exit;
  }
  term::TerminalApp app;
  return app.run(static_cast<int>(args.size()), raw.data());
}
