#include "app/app_main.h"
#include "calculator_app.h"

int desk_app_main(int argc, char* argv[]) {
  if (const auto exit = DeskApp::forwardToRunning(desk_calc::wire::kClient, argc, argv)) {
    return *exit;
  }
  CalculatorApp app;
  return app.run(argc, argv);
}
