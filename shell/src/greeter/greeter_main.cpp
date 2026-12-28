#include "dbus/network/openvpn_import.h"
#include "greeter/greeter_host.h"
#include "time/time_locale.h"

#include <cstdio>
#include <cstring>
#include <print>

// The modes of the `andromeda-shell` launcher (src/main.cpp) that must not map the shell.
extern "C" __attribute__((visibility("default"))) int andromeda_greeter_main_v1(int argc, char* argv[]) {
  // NetworkManager's importer, in a process of its own (andromeda-services dbus/network/openvpn_import.h).
  if (argc == 3 && std::strcmp(argv[1], "vpn-import") == 0) {
    return openvpn_import::helperMain(argv[2]);
  }
  // greetd starts the greeter without the system locale environment.
  if (!initializeTimeLocale()) {
    std::println(stderr, "greeter: could not initialize LC_TIME; check that the locale is installed");
  }
  return runGreeterHost(argc, argv);
}
