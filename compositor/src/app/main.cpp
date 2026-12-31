#include "app/front_door.h"
#include "cli/debug.h"
#include "cli/ipc_client.h"
#include "cli/update.h"
#include "config/config.h"
#include "settings/config_diag.h"
#include "settings/keybind_parse.h"
#include "config/overrides.h"
#include "config/plain_start.h"
#include "config/schema.h"
#include "core/application_scope.h"
#include "core/build_info.h"
#include "core/fdlimit.h"
#include "core/log.h"
#include "core/log_wlr.h"
#include "core/process.h"
#include "core/scanout_keeper.h"
#include "protocols/heap.h"
#include "config/action_groups.h"
#include "protocols/xdg_dirs.h"
#include "server/ipc.h"
#include "server/ipc_commands.h"
#include "config/change.h"
#include "config/loader.h"
#include "config/store.h"
#include "protocols/toml.h"
#include "core/agent_session.h"
#include "shell_link/client_trust.h"
#include "core/greeter_mode.h"
#include "server/server.h"
#include "wlr.h"
#include "protocols/crash_capture.h"
#include "protocols/crash_times.h"
#include "protocols/run_record.h"

#include <algorithm>
#include <csignal>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <charconv>
#include <format>
#include <optional>
#include <sched.h>
#include <sys/auxv.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <print>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifdef __GLIBC__
#ifdef ANDROMEDA_USE_JEMALLOC
#include <jemalloc/jemalloc.h>
#else
#include <malloc.h>
#endif
#endif

namespace {
  constexpr Logger kLog("main");
  // Reads setup files in a sandbox.
  constexpr const char* kSetupHelper = "/usr/lib/andromeda/andromeda-setup";
  constexpr const char* kAgentHelper = "/usr/lib/andromeda/andromeda-agent-broker";

  int validateConfig(int argc, char** argv) {
    const char* configPath = nullptr;
    for (int i = 3; i < argc; ++i) {
      if (std::strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
        configPath = argv[++i];
      } else {
        std::println(stderr, "error: unknown option '{}' for config validate", argv[i]);
        return EXIT_FAILURE;
      }
    }

    andromeda::loadConfig(configPath);
    const auto& diags = andromeda::configDiagnostics();
    if (diags.empty()) {
      std::println("config: ok ({})", andromeda::configRootPath().string());
      return EXIT_SUCCESS;
    }
    // One write a line: the log thread writes to stderr too and would land inside a line written in parts.
    const auto report = [](std::string_view severity, const std::string& loc, const std::string& message) {
      std::fputs(std::format("{}: {}{}{}\n", severity, loc, loc.empty() ? "" : ": ", message).c_str(), stderr);
    };
    for (const auto& d : diags) {
      const std::string loc = d.location();
      if (d.severity == andromeda::ConfigDiagnostic::Severity::Error) {
        report("error", loc, d.message);
      } else {
        report("warning", loc, d.message);
      }
    }
    std::println(stderr, "configuration invalid");
    return EXIT_FAILURE;
  }

  int printConfigSchema(bool json) {
    const andromeda::registry::Descriptions keys = andromeda::registry::describeConfig(andromeda::Config{});
    if (!json) {
      std::print("{}", andromeda::configSchemaSummary(keys));
      return EXIT_SUCCESS;
    }
    // Same rule as --version: a build outside git reports "unknown", which is no revision at all.
    const std::string_view revision = andromeda::build_info::revision();
    const bool knownRevision = !revision.empty() && revision != "unknown";
    std::print(
        "{}",
        andromeda::configSchemaJson(
            keys, andromeda::build_info::version(), knownRevision ? std::optional(revision) : std::nullopt
        )
    );
    return EXIT_SUCCESS;
  }

  int exportConfig(bool full) {
    setConsoleLogging(false);
    andromeda::loadConfig(nullptr);
    // A file that does not load leaves the built-in defaults active: printing those would lose the user's settings.
    bool failed = false;
    for (const auto& d : andromeda::configDiagnostics()) {
      if (d.severity == andromeda::ConfigDiagnostic::Severity::Error) {
        const std::string loc = d.location();
        std::println(stderr, "error: {}{}", loc.empty() ? "" : loc + ": ", d.message);
        failed = true;
      }
    }
    if (failed) {
      return EXIT_FAILURE;
    }
    const andromeda::ConfigStore& store = andromeda::configStore();
    toml::table effective = store.effective();
    if (toml::table* binds = effective["keybinds"].as_table()) {
      toml::table spelled;
      for (auto& [chord, bind] : *binds) {
        spelled.insert_or_assign(andromeda::canonicalChord(chord.str()), std::move(bind));
      }
      *binds = std::move(spelled);
    }
    std::ostringstream out;
    if (full) {
      const nlohmann::json document = andromeda::configoverrides::activeDocument(effective, store.config());
      out << andromeda::configoverrides::toToml(document);
    } else {
      out << effective;
    }
    std::println("{}", out.str());
    return EXIT_SUCCESS;
  }

  // Becomes `helper`, which gets the same arguments; returns only when it does not start.
  int runHelper(const char* helper, char** argv) {
    execv(helper, argv);
    std::println(stderr, "error: cannot start {}: {}", helper, std::strerror(errno));
    return EXIT_FAILURE;
  }

  void printHelp(FILE* stream) {
    auto heading = [stream](std::string_view title) { std::println(stream, "\n{}:", title); };
    auto row = [stream](std::string_view cmd, std::string_view desc) {
      std::println(stream, "  {:<30} {}", cmd, desc);
    };
    auto specRows = [&row](andromeda::IpcCommandGroup group) {
      for (const auto& spec : andromeda::ipcCommands()) {
        if (spec.group != group) {
          continue;
        }
        std::string cmd = andromeda::cliName(spec);
        if (!spec.argSpec.empty()) {
          cmd += ' ';
          cmd += spec.argSpec;
        }
        row(cmd, spec.description);
      }
    };

    std::println(stream, "andromeda {}: a wayland compositor\n", andromeda::build_info::version());
    std::println(stream, "Usage: andromeda [-s <command>] [-c <config>]   run the compositor");
    std::println(stream, "       andromeda <command> [args...]            run a command");

    heading("Compositor options");
    row("-s <command>", "spawn <command> once the compositor starts");
    row("-c <config>", "use <config> instead of the default config path");
    row("--trust-binary <path>", "grant privileged globals to <path> (a path ending in / grants all under it); dev and test runs");
    row("--greeter", "login screen session: run only the -s client, exit with it (default config /etc/andromeda/greeter.toml)");

    heading("Control the running compositor");
    specRows(andromeda::IpcCommandGroup::Control);
    specRows(andromeda::IpcCommandGroup::Config);

    heading("Inspect the running compositor");
    specRows(andromeda::IpcCommandGroup::Inspect);
    {
      std::string names;
      for (const auto& name : andromeda::Ipc::kEventNames) {
        if (!names.empty()) {
          names += ", ";
        }
        names += name;
      }
      row("subscribe <event>[,<event>…]", "stream events as JSON lines");
      std::println(stream, "{:>33}{}", "", "events: " + names);
    }

    heading("Agents and scripts");
    row("actions [--json]", "list the actions of the desktop and its apps");
    row("act <action> [--arg value]...", "run an action");
    row("state [path]", "print the desktop's state as JSON, such as windows");
    row("mcp", "serve this desktop to an agent over MCP, on stdin and stdout");

    heading("Configuration, without a running compositor");
    row("config validate [-c <config>]", "check the config file");
    row("config schema [--json]", "count or describe every config key");
    row("config export [merged|full]", "print the settings as one TOML file; full adds the defaults");
    row("config chords <chord>...", "print each shortcut as config export spells it");

    heading("One file with your whole setup");
    row("setup export [FILE]", "save look, desktop, shortcuts and app settings");
    row("setup show FILE", "what a setup file holds");
    row("setup diff FILE", "what differs from this desktop");
    row("setup check FILE", "exit nonzero when this desktop differs");
    row("setup apply FILE", "use the setup in this file");
    row("setup keep", "keep the setup that was just applied");
    row("setup undo", "go back to the settings before it");
    row("setup list", "the setups applied before");
    row("setup restore N", "go back to the settings before setup N");

    if (std::ranges::any_of(andromeda::ipcCommands(), [](const auto& spec) {
          return spec.group == andromeda::IpcCommandGroup::Harness;
        })) {
      heading("Test harness");
      specRows(andromeda::IpcCommandGroup::Harness);
    }

    heading("Debugging, without a running compositor");
    row("debug crashes [--since 1h] [--json]", "list crash reports and core dumps");
    row("debug log [component|all] [--since 15m]", "show warnings and errors from the journal");
    row("  [--level warning] [--grep RE]", "components: compositor, shell, greeter, system, link");
    row("debug report [--since 1h]", "write one file with versions, errors, crash reports and logs");

    heading("Other");
    row("update", "check for and install updates");
    row("help | -h | --help", "show this help");
    row("-v | -V | --version", "print version");

    std::println(stream, "\nRun `andromeda msg --help` to list all available actions for `msg` and keybinds.");
  }
} // namespace

#ifdef ANDROMEDA_USE_JEMALLOC
// Read by jemalloc before its first allocation. Few arenas and fast dirty/muzzy decay bound fragmentation and return
// freed pages to the OS promptly. The background thread runs decay even while the compositor is idle, otherwise pages
// freed by a burst would wait for the next allocation to be returned.
// thp:never keeps the kernel from backing the sparse heap with 2 MiB pages when transparent huge pages are `always`.
const char* malloc_conf =
    "background_thread:true,narenas:2,dirty_decay_ms:1000,muzzy_decay_ms:5000,lg_tcache_max:12,thp:never";
#endif

namespace {

  // The cap_sys_nice file capability (GPU high priority, SCHED_RR) makes this a secure-exec process: glibc drops LD_*,
  // TMPDIR, LOCPATH, GLIBC_TUNABLES and more from environ, and the kernel marks it non-dumpable. Spawned apps would
  // inherit the trimmed environment, and core dumps and perf attach would stop. The kernel keeps the full initial
  // environment in /proc/self/environ: put back each variable glibc removed, and allow dumps again.
  void restoreSecureExecState() {
    if (getauxval(AT_SECURE) == 0) {
      return;
    }
    if (FILE* initial = std::fopen("/proc/self/environ", "r")) {
      std::string entry;
      for (int c = std::fgetc(initial);; c = std::fgetc(initial)) {
        if (c != EOF && c != '\0') {
          entry.push_back(static_cast<char>(c));
          continue;
        }
        const std::size_t eq = entry.find('=');
        if (eq != std::string::npos && eq > 0) {
          const std::string name = entry.substr(0, eq);
          if (std::getenv(name.c_str()) == nullptr) {
            setenv(name.c_str(), entry.c_str() + eq + 1, 0);
          }
        }
        entry.clear();
        if (c == EOF) {
          break;
        }
      }
      std::fclose(initial);
    }
    prctl(PR_SET_DUMPABLE, 1);
  }

  // Frames must not wait behind CPU-bound clients: under a 32-job build the main thread waited 0.65 ms per wake-up at
  // SCHED_OTHER (15 us idle). SCHED_RR runs it before every normal task, as KWin does. RESET_ON_FORK keeps worker
  // threads and spawned clients at normal priority. Kernel RT throttling still leaves 5% of each CPU to normal tasks.
  void raiseMainThreadPriority() {
    constexpr int kPriority = 2;
    sched_param param{};
    param.sched_priority = kPriority;
    if (sched_setscheduler(0, SCHED_RR | SCHED_RESET_ON_FORK, &param) != 0) {
      kLog.warn("real-time scheduling unavailable ({}); frames may stall under CPU load", std::strerror(errno));
      return;
    }
    kLog.info("main thread runs SCHED_RR priority {}", kPriority);
  }

} // namespace

int main(int argc, char** argv) {
  restoreSecureExecState();
#if defined(__GLIBC__) && !defined(ANDROMEDA_USE_JEMALLOC)
  // glibc fallback when jemalloc is unavailable: a bounded arena count keeps a
  // long-running compositor from fragmenting across per-thread arenas.
  mallopt(M_ARENA_MAX, 2);
#endif
  if (argc >= 2) {
    auto isJsonFlag = [](const char* arg) { return std::strcmp(arg, "--json") == 0 || std::strcmp(arg, "-j") == 0; };
    auto isHelpFlag = [](const char* arg) { return std::strcmp(arg, "--help") == 0 || std::strcmp(arg, "-h") == 0; };

    // Commands that read the config without a running compositor.
    if (std::strcmp(argv[1], "config") == 0) {
      if (argc >= 3 && std::strcmp(argv[2], "validate") == 0) {
        return validateConfig(argc, argv);
      }
      if (argc >= 3 && std::strcmp(argv[2], "schema") == 0) {
        bool json = false;
        for (int i = 3; i < argc; ++i) {
          if (isHelpFlag(argv[i])) {
            printHelp(stdout);
            return EXIT_SUCCESS;
          }
          if (!isJsonFlag(argv[i])) {
            printHelp(stderr);
            return EXIT_FAILURE;
          }
          json = true;
        }
        return printConfigSchema(json);
      }
      if (argc >= 3 && std::strcmp(argv[2], "export") == 0) {
        const std::string_view mode = argc >= 4 ? argv[3] : "merged";
        if (argc > 4 || (mode != "merged" && mode != "full")) {
          const bool help = argc == 4 && isHelpFlag(argv[3]);
          printHelp(help ? stdout : stderr);
          return help ? EXIT_SUCCESS : EXIT_FAILURE;
        }
        return exportConfig(mode == "full");
      }
      if (argc >= 4 && std::strcmp(argv[2], "chords") == 0) {
        for (int i = 3; i < argc; ++i) {
          std::println("{}", andromeda::canonicalChord(argv[i]));
        }
        return EXIT_SUCCESS;
      }
      if (argc >= 3) {
        const auto* spec = andromeda::findIpcCommand(std::format("config-{}", argv[2]));
        if (spec != nullptr && spec->group == andromeda::IpcCommandGroup::Config) {
          if (argc == 4 && isHelpFlag(argv[3])) {
            std::println("Usage: andromeda {} {}\n\n{}", andromeda::cliName(*spec), spec->argSpec, spec->description);
            return EXIT_SUCCESS;
          }
          std::string arg;
          bool jf = false;
          for (int i = 3; i < argc; ++i) {
            if (isJsonFlag(argv[i])) {
              jf = true;
              continue;
            }
            arg += arg.empty() ? "" : " ";
            arg += argv[i];
          }
          if (arg.empty()) {
            printHelp(stderr);
            return EXIT_FAILURE;
          }
          return andromeda::runIpcCommand(*spec, arg, jf);
        }
      }
      const bool help = argc >= 3 && isHelpFlag(argv[2]);
      printHelp(help ? stdout : stderr);
      return help ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (std::strcmp(argv[1], "debug") == 0) {
      return andromeda::runDebug(
          argc - 1, argv + 1, std::format("{} ({})", andromeda::build_info::version(), andromeda::build_info::revision())
      );
    }
    if (std::strcmp(argv[1], "update") == 0) {
      if (argc == 2) {
        return andromeda::runUpdate();
      }
      const bool help = isHelpFlag(argv[2]);
      printHelp(help ? stdout : stderr);
      return help ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (std::strcmp(argv[1], "setup") == 0) {
      return runHelper(kSetupHelper, argv + 1);
    }
    if (constexpr std::array<std::string_view, 4> kAgentCommands{"act", "state", "actions", "mcp"};
        std::ranges::contains(kAgentCommands, std::string_view(argv[1]))) {
      return runHelper(kAgentHelper, argv);
    }
    if (std::strcmp(argv[1], "help") == 0 || std::strcmp(argv[1], "-h") == 0 || std::strcmp(argv[1], "--help") == 0) {
      printHelp(stdout);
      return EXIT_SUCCESS;
    }
    if (std::strcmp(argv[1], "--version") == 0 || std::strcmp(argv[1], "-v") == 0 || std::strcmp(argv[1], "-V") == 0) {
      constexpr std::string_view unknownRevision = "unknown";
      const std::string_view revision = andromeda::build_info::revision();
      if (!revision.empty() && revision != unknownRevision) {
        std::println("andromeda {} ({})", andromeda::build_info::version(), revision);
      } else {
        std::println("andromeda {}", andromeda::build_info::version());
      }
      return EXIT_SUCCESS;
    }

    // IPC subcommands

    // Not an IpcCommandSpec: the reply is a stream, not one response, so it has its own client path.
    if (std::strcmp(argv[1], "subscribe") == 0) {
      std::vector<std::string> events;
      for (int i = 2; i < argc; ++i) {
        if (isHelpFlag(argv[i])) {
          printHelp(stdout);
          return EXIT_SUCCESS;
        }
        // Comma-separated or repeated arguments, so `subscribe workspaces,windows` and `subscribe workspaces windows`
        // both work.
        std::string_view arg{argv[i]};
        while (!arg.empty()) {
          const size_t comma = arg.find(',');
          std::string_view name = arg.substr(0, comma);
          if (!name.empty()) {
            events.emplace_back(name);
          }
          if (comma == std::string_view::npos) {
            break;
          }
          arg.remove_prefix(comma + 1);
        }
      }
      if (events.empty()) {
        std::println(stderr, "error: subscribe requires at least one event");
        printHelp(stderr);
        return EXIT_FAILURE;
      }
      return andromeda::runIpcSubscribe(events);
    }

    if (const auto* spec = andromeda::findIpcCommand(argv[1]);
        spec != nullptr && spec->group != andromeda::IpcCommandGroup::Config) {
      if (!spec->takesArg) {
        bool jf = false;
        for (int i = 2; i < argc; ++i) {
          if (isHelpFlag(argv[i])) {
            printHelp(stdout);
            return EXIT_SUCCESS;
          }
          if (isJsonFlag(argv[i])) {
            jf = true;
          } else {
            printHelp(stderr);
            return EXIT_FAILURE;
          }
        }
        return andromeda::runIpcCommand(*spec, {}, jf);
      }

      // Help only when -h/--help is the immediate argument (not buried in spawn args).
      if (argc == 3 && isHelpFlag(argv[2])) {
        std::println("Usage: andromeda {} {}", spec->name, spec->argSpec);
        if (spec->name != "msg") {
          std::println("");
          std::println("{}", spec->description);
          return EXIT_SUCCESS;
        }
        std::println("");
        std::println("Send an action to the running compositor.");
        std::println("Use `msg spawn <cmd...>` as shorthand for `msg spawn:<cmd...>`.");
        std::println("Available actions, grouped by area:");
        for (const andromeda::Group group : andromeda::fixedGroupOrder()) {
          std::vector<std::string> names;
          std::vector<std::string_view> summaries;
          for (const auto& actionSpec : andromeda::actionSpecs()) {
            if (andromeda::groupForAction(actionSpec.action) != group) {
              continue;
            }
            names.emplace_back(
                actionSpec.param.empty() ? std::string(actionSpec.name)
                                         : std::format("{}:{}", actionSpec.name, actionSpec.param)
            );
            summaries.push_back(actionSpec.summary);
          }
          if (names.empty()) {
            continue;
          }
          // Pad per group: a single global column would push every summary past the width of the widest name in the
          // table, which only one group actually needs.
          size_t width = 0;
          for (const auto& name : names) {
            width = std::max(width, name.size());
          }
          std::println("");
          std::println("{}", andromeda::groupTitle(group));
          for (size_t i = 0; i < names.size(); ++i) {
            std::println("  {:<{}}  {}", names[i], width, summaries[i]);
          }
        }
        return EXIT_SUCCESS;
      }

      bool jf = false;
      // Collect non-flag args; for spawn, everything after "spawn" is literal.
      std::vector<const char*> args;
      bool inSpawnTail = false;
      for (int i = 2; i < argc; ++i) {
        if (!inSpawnTail && isJsonFlag(argv[i])) {
          jf = true;
        } else {
          args.push_back(argv[i]);
          // Once we see "spawn" as the first non-flag arg and there are more,
          // everything after belongs to the command (no flag stripping).
          if (args.size() == 1 && std::strcmp(argv[i], "spawn") == 0) {
            inSpawnTail = true;
          }
        }
      }

      if (args.empty()) {
        printHelp(stderr);
        return EXIT_FAILURE;
      }

      std::string actionString;
      if (std::strcmp(args[0], "spawn") == 0 && args.size() > 1) {
        actionString = "spawn:";
        for (size_t i = 1; i < args.size(); ++i) {
          if (i > 1) {
            actionString += ' ';
          }
          actionString += args[i];
        }
      } else {
        for (size_t i = 0; i < args.size(); ++i) {
          if (i > 0) {
            actionString += ' ';
          }
          actionString += args[i];
        }
      }
      return andromeda::runIpcCommand(*spec, actionString, jf);
    }
  }

  // If argv[1] exists and doesn't start with '-', it's an unknown subcommand.
  if (argc >= 2 && argv[1][0] != '-') {
    printHelp(stderr);
    return EXIT_FAILURE;
  }

#ifndef NDEBUG
  setLogLevel(LogLevel::Debug);
#endif
  const andromeda::run_record::LogEnd lastLog = andromeda::run_record::logEnd("andromeda.log");
  initLogFile("andromeda.log", TtyStdio::Redirect);
  andromeda::crash::install(
      "andromeda", std::format("{} ({})", andromeda::build_info::version(), andromeda::build_info::revision())
  );
  initLogLevelFromEnvironment();
  // wlroots debug output is mostly per-frame scan-out and buffer chatter, so it stays opt-in.
  const char* wlrDebug = std::getenv("ANDROMEDA_WLR_DEBUG");
  const bool wlrDebugEnabled = wlrDebug != nullptr && std::strcmp(wlrDebug, "1") == 0;
  wlr_log_init(wlrDebugEnabled ? WLR_DEBUG : WLR_INFO, wlrLogHandler);

  raiseFileDescriptorLimit();

  const char* startupCmd = nullptr;
  const char* configPath = nullptr;
  std::string_view agentOutput = "1920x1080";
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
      startupCmd = argv[++i];
    } else if (std::strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
      configPath = argv[++i];
    } else if (std::strcmp(argv[i], "--trust-binary") == 0 && i + 1 < argc) {
      andromeda::addTestBinary(argv[++i]);
    } else if (std::strcmp(argv[i], "--greeter") == 0) {
      andromeda::setGreeterMode(true);
    } else if (std::strcmp(argv[i], "--agent-session") == 0 && i + 1 < argc) {
      const std::string_view text = argv[++i];
      uint32_t id = 0;
      const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), id);
      if (ec != std::errc{} || end != text.data() + text.size() || id == 0) {
        std::println(stderr, "error: --agent-session needs a positive id");
        return EXIT_FAILURE;
      }
      andromeda::setAgentSession(id);
    } else if (std::strcmp(argv[i], "--agent-output") == 0 && i + 1 < argc) {
      agentOutput = argv[++i];
    } else {
      printHelp(stderr);
      return EXIT_FAILURE;
    }
  }

  if (const std::optional<uint32_t> session = andromeda::agentSession()) {
    const std::string runtimeDir = xdg::runtimeDir();
    if (andromeda::greeterMode() || startupCmd != nullptr || runtimeDir.empty()) {
      std::println(stderr, "error: --agent-session takes no --greeter or -s and needs XDG_RUNTIME_DIR");
      return EXIT_FAILURE;
    }
    // Headless, never nested in the user's session, and with its own state directory, so nothing it saves
    // (session.json, grants) replaces the user's.
    setenv("WLR_BACKENDS", "headless", 1);
    setenv("WLR_LIBINPUT_NO_DEVICES", "1", 1);
    setenv("WLR_HEADLESS_OUTPUTS", "1", 1);
    for (const char* name : {"WAYLAND_DISPLAY", "WAYLAND_SOCKET", "DISPLAY", "NOTIFY_SOCKET"}) {
      unsetenv(name);
    }
    const std::filesystem::path state = std::filesystem::path(runtimeDir) / std::format("andromeda-agent-{}", *session);
    std::filesystem::create_directories(state);
    setenv("XDG_STATE_HOME", state.c_str(), 1);
    // The `andromeda` CLI in the agent's apps talks to this instance, not to the user's compositor.
    setenv("ANDROMEDA_SOCKET", std::format("{}/andromeda-wayland-agent-{}.sock", runtimeDir, *session).c_str(), 1);
  }

  if (andromeda::greeterMode()) {
    if (startupCmd == nullptr) {
      std::println(stderr, "error: --greeter needs -s <greeter command>");
      return EXIT_FAILURE;
    }
    // Optional file: an explicit path that is missing raises the config error banner on the login screen.
    if (configPath == nullptr && std::filesystem::exists("/etc/andromeda/greeter.toml")) {
      configPath = "/etc/andromeda/greeter.toml";
    }
  }

  // The greeter is stopped by greetd and an agent's screen by its agent: neither end says anything.
  std::optional<andromeda::run_record::RunRecord> runRecord;
  if (!andromeda::greeterMode() && !andromeda::agentSession()) {
    runRecord.emplace(
        "andromeda", std::format("{} ({})", andromeda::build_info::version(), andromeda::build_info::revision()), lastLog
    );
  }

  // A crash during startup (systemd then starts the compositor again) must leave whole lines up to the crash.
  flushLogFileEachLineFor(std::chrono::seconds(15));
  try {
    kLog.info("starting andromeda version={} commit={}", andromeda::build_info::version(), andromeda::build_info::revision());
    // The event loop takes SIGINT and SIGTERM through a signalfd, which only works while every thread blocks them.
    // Block them before any worker thread starts, so a worker never takes the signal's default action.
    sigset_t terminate;
    sigemptyset(&terminate);
    sigaddset(&terminate, SIGINT);
    sigaddset(&terminate, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &terminate, nullptr);
    // Only the unit of the user's session counts crashes.
    if (!andromeda::greeterMode()
        && !andromeda::agentSession()
        && andromeda::isDirectSystemdService(getpid(), std::getenv("SYSTEMD_EXEC_PID"))
        && andromeda::plainStartDue(
            andromeda::crash_times::read(xdg::runtimeDir() + "/andromeda-compositor-crashes"),
            andromeda::crash_times::now()
        )) {
      kLog.warn("plain start after repeated crashes: effects, window rules and the user's start commands are off");
      andromeda::configStore().setPlain(true);
    }
    andromeda::loadConfig(configPath);
    if (andromeda::agentSession()) {
      // Every reload keeps these: the agent's screen draws no glass or motion and starts no autostart apps.
      std::string errors;
      if (!andromeda::configLoader()
               .applyOverrides(
                   toml::parse(
                       std::format(
                           "[appearance]\nreduce_transparency = true\nreduce_motion = true\n[general]\nautostart = []\n"
                           "[output.HEADLESS-1]\nmode = \"{}\"\nscale = 1.0\n",
                           agentOutput
                       )
                   ),
                   false, errors
               )
               .success) {
        kLog.error("agent session: config overrides failed: {}", errors);
        return EXIT_FAILURE;
      }
    }
    raiseMainThreadPriority();
    andromeda::Server server{andromeda::makeFrontDoor};

    // SIGINT and SIGTERM are handled on the event loop by the server itself.
    // Exited children are reaped by a SIGCHLD handler. Every fork in Server
    // restores the default before exec.
    andromeda::installChildReaper();

    if (!server.start(startupCmd)) {
      kLog.error("failed to start server");
      return EXIT_FAILURE;
    }
    if (const std::optional<uint32_t> session = andromeda::agentSession()) {
      // Its owner holds the other end of stdin: a compositor that is gone ends it.
      wl_event_loop_add_fd(
          wl_display_get_event_loop(server.display()), STDIN_FILENO, 0,
          [](int /*fd*/, uint32_t /*mask*/, void* data) {
            wl_display_terminate(static_cast<wl_display*>(data));
            return 0;
          },
          server.display()
      );
      std::println("agent-session ready {}/wayland-agent-{}", xdg::runtimeDir(), *session);
      std::fflush(stdout);
    }

    // Startup allocates heavily (config, scene tree, xwayland, banners) and none of that peak is needed once the
    // session is up. Purge the excess pages so steady-state RSS tracks what the session actually uses.
#ifdef ANDROMEDA_USE_JEMALLOC
    // Log the effective configuration once so a wrong malloc_conf shows up in
    // the startup log instead of silently degrading allocator behavior.
    unsigned narenas = 0;
    size_t size = sizeof(narenas);
    mallctl("opt.narenas", &narenas, &size, nullptr, 0);
    size_t dirtyDecayMs = 0;
    size = sizeof(dirtyDecayMs);
    mallctl("opt.dirty_decay_ms", &dirtyDecayMs, &size, nullptr, 0);
    kLog.info("jemalloc: narenas={} dirty_decay_ms={}ms", narenas, dirtyDecayMs);
#endif
    if (const int purgeResult = heap::releaseFree(); purgeResult != 0) {
      kLog.warn("failed to purge jemalloc arenas: {}", std::strerror(purgeResult));
    }

    if (!server.run()) {
      kLog.error("failed to start server");
      return EXIT_FAILURE;
    }
    // An inactive session lost the display to the next compositor (logout hand-off): nothing to hold.
    if (server.session() == nullptr || server.session()->active) {
      andromeda::scanout_keeper::holdForNextCompositor(server.backend());
    }
    kLog.info("shutting down");
    if (runRecord) {
      runRecord->endedCleanly();
    }
    return EXIT_SUCCESS;
  } catch (const std::exception& ex) {
    kLog.error("{}", ex.what());
    return EXIT_FAILURE;
  }
}
