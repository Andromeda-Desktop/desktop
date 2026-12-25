#include "app/app_main.h"
#include "player_app.h"

#include <cstdlib> // __GLIBC__
#ifdef __GLIBC__
#include <malloc.h>
#endif

int desk_app_main(int argc, char* argv[]) {
#ifdef __GLIBC__
  // Each frame for Up next runs a decoder on threads of its own. With glibc's usual 8 heaps per core, every one of them
  // kept about 10 MB; the shell and the compositor use two as well.
  mallopt(M_ARENA_MAX, 2);
#endif
  if (const auto exit = DeskApp::forwardToRunning(PlayerApp::kAppId, argc, argv)) {
    return *exit;
  }
  PlayerApp app;
  return app.run(argc, argv);
}
