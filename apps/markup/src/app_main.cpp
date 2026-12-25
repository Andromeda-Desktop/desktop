#include "app/app_main.h"

#include "markup_app.h"

#include <chrono>
#include <string_view>

int desk_app_main(int argc, char* argv[]) {
  // The bus starts it for the shell's first picture; it waits for that instead of opening a window.
  bool service = false;
  for (int i = 1; i < argc; ++i) {
    service = service || std::string_view(argv[i]) == "--service";
  }
  if (!service) {
    if (const auto exit = DeskApp::forwardToRunning(markup_wire::kApp, argc, argv)) {
      return *exit;
    }
  }
  markup_app::MarkupApp app;
  return service ? app.run(argc, argv, std::chrono::minutes(1)) : app.run(argc, argv);
}
