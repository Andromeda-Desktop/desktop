#include "languages.h"

#include <cstdio>
#include <cstdlib>

using namespace editor;

namespace {
  int failures = 0;

  void expect(const char* path, std::string_view head, std::string_view want) {
    const auto got = detectLanguage(path, head);
    if (got != want) {
      std::fprintf(stderr, "FAIL: %s %.*s: got %.*s, want %.*s\n", path, static_cast<int>(head.size()), head.data(),
                   static_cast<int>(got.size()), got.data(), static_cast<int>(want.size()), want.data());
      ++failures;
    }
  }
}

int main() {
  expect("/tmp/slack-manifest.json", "{\n", "JSON");
  expect("/tmp/notes.TXT", "", "Plain text");
  expect("/tmp/Main.CPP", "", "C++");
  expect("/tmp/config.yml", "", "YAML");
  expect("/tmp/Cargo.lock", "", "TOML");
  expect("/home/u/.bashrc", "", "Shell");
  expect("/src/Makefile", "#!/usr/bin/env python3\n", "Makefile");
  expect("/src/build.mk", "", "Makefile");
  expect("/bin/tool", "#!/bin/sh\necho\n", "Shell");
  expect("/bin/tool", "#!/usr/bin/env -S python3.12 -u\n", "Python");
  expect("/bin/tool", "#!/usr/bin/env LC_ALL=C node --inspect\n", "JavaScript");
  expect("/bin/tool", "#!/usr/bin/lua5.4", "Lua");
  expect("/bin/tool", "#!/usr/bin/env fish\n", "Plain text");
  expect("/bin/tool", "#!\n", "Plain text");
  expect("/bin/tool", "echo #!/bin/sh\n", "Plain text");
  expect("/etc/systemd/user/x.service", "", "INI");
  expect("/tmp/fix.patch", "", "Diff");
  expect("/tmp/app.tsx", "", "TSX");
  if (languages().front().name != "Plain text") {
    std::fprintf(stderr, "FAIL: Plain text is not first\n");
    ++failures;
  }
  if (languageNamed("Shell").commentOpen != "# " || languageNamed("Lua").commentOpen != "-- " ||
      !languageNamed("JSON").commentOpen.empty()) {
    std::fprintf(stderr, "FAIL: each language comments its own way\n");
    ++failures;
  }
  return failures == 0 ? 0 : 1;
}
