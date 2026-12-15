#include "system/launch_context.h"

#include <cstdio>
#include <string>
#include <vector>

int main(int argc, char** argv) {
  std::vector<std::string> uris;
  for (int i = 1; i < argc; ++i) {
    GFile* file = g_file_new_for_path(argv[i]);
    auto* uri = g_file_get_uri(file);
    uris.emplace_back(uri);
    g_free(uri);
    g_object_unref(file);
  }
  int tokens = 0;
  bool failed = false;
  app_launch::openUris(uris, [&](const std::string&) {
    ++tokens;
    return std::string{};
  }, [&](std::size_t index, const GError* error) {
    std::fprintf(stderr, "cannot open %zu: %s\n", index, error ? error->message : "?");
    failed = true;
  });
  return !failed && tokens == 1 ? 0 : 1;
}
