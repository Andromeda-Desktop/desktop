#include "app/app_main.h"

#include "time_window.h"

int desk_app_main(int argc, char* argv[]) {
  if (const auto exit = DeskApp::forwardToRunning(TimeWindow::kAppId, argc, argv)) {
    return *exit;
  }
  TimeWindow app;
  return app.run(argc, argv);
}
