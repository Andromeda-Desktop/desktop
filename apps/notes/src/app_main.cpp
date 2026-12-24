#include "app/app_main.h"
#include "notes_app.h"

int desk_app_main(int argc, char* argv[]) {
  if (const auto exit = DeskApp::forwardToRunning(notes::NotesApp::kAppId, argc, argv)) {
    return *exit;
  }
  notes::NotesApp app;
  return app.run(argc, argv);
}
