#include "app/app_main.h"
#include "editor.h"

#include <cstdio>

int desk_app_main(int argc, char* argv[]) {
  for (int i=1;i<argc && std::string_view(argv[i])!="--";++i) {
    if (std::string_view(argv[i])!="--wait") continue;
    auto request=i==1 ? editor::WaitRequest::parse(argc,argv) : std::nullopt;
    if (!request) {
      std::fputs("usage: andromeda-editor --wait [--] FILE...\n",stderr);
      return 2;
    }
    int result=1;
    editor::Path state;
    {
      editor::Editor app(&*request);
      state=app.state().path();
      result=app.run(1,argv);
    }
    std::error_code ec;
    std::filesystem::remove(state,ec);
    std::filesystem::remove(state.parent_path(),ec);
    return result ? result : request->status();
  }
  if (auto result = DeskApp::forwardToRunning(editor::Editor::id, argc, argv)) return *result;
  editor::Editor app;
  return app.run(argc, argv);
}
