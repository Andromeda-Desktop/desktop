#include "app/app_main.h"
#include "store_window.h"

int desk_app_main(int argc, char* argv[]) {
  if (const auto exit = DeskApp::forwardToRunning(StoreWindow::kAppId, argc, argv)) {
    return *exit;
  }
  StoreWindow app;
  return app.run(argc, argv);
}
