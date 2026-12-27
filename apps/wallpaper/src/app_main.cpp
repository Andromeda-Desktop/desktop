#include "app/app_main.h"
#include "dbus/shell1/wallpaper_wire.h"
#include "wallpaper_app.h"

int desk_app_main(int argc, char* argv[]) {
  if (const auto exit = DeskApp::forwardToRunning(wallpaper_wire::kApp, argc, argv)) {
    return *exit;
  }
  WallpaperApp app;
  return app.run(argc, argv);
}
