#include "annotations.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace {
  int failures = 0;
  void check(const char* what, bool ok) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s\n", what);
      ++failures;
    }
  }
} // namespace

int main() {
  using namespace viewer::annot;
  char dir[] = "/tmp/andromeda-signature-XXXXXX";
  if (!mkdtemp(dir) || setenv("XDG_DATA_HOME", dir, 1) != 0) {
    return 1;
  }
  const std::vector<Stroke> strokes{{{8, 24}, {24, 8}, {40, 24}}};
  const Signature drawn = drawSignature(strokes, 48, 32);
  // Neither midpoint is an input event: dots alone leave both transparent.
  const auto inked = [&](int x, int y) { return drawn.pixels[static_cast<std::size_t>(y * 48 + x) * 4 + 3] != 0; };
  check("a line joins the points", inked(16, 15) && inked(32, 15) && !inked(2, 2));
  check("a finer picture", drawSignature(strokes, 48, 32, 2.0F).width == 96);
  const Signature cut = trimmed(drawn);
  check("without its edges", cut.width > 30 && cut.width < 40 && cut.height < 24);
  check("nothing drawn", trimmed(drawSignature({}, 48, 32)).pixels.empty() && saveSignature({}).empty());

  const auto first = saveSignature(cut);
  const auto read = loadSignature(first);
  check("kept as it was", read && read->width == cut.width && read->pixels == cut.pixels);
  const auto second = saveSignature(typeSignature("Asha Rai", "serif"));
  std::error_code ec;
  std::filesystem::last_write_time(first, std::filesystem::last_write_time(second) - std::chrono::seconds(5), ec);
  check("the newest first", signatures() == std::vector{second, first});
  useSignature(first);
  check("then the one used last", signatures().front() == first);
  removeSignature(first);
  check("one is gone", signatures() == std::vector{second});
  // An older Viewer kept one signature beside the folder.
  std::filesystem::copy_file(second, std::filesystem::path(dir) / "andromeda" / "signature.png", ec);
  check("the old one moves in", signatures().size() == 2 && !std::filesystem::exists(std::filesystem::path(dir) / "andromeda" / "signature.png"));
  std::filesystem::remove_all(dir);

  // A 2 x 1 picture turned right stands, its left pixel on top.
  const Signature pair{2, 1, {1, 1, 1, 1, 2, 2, 2, 2}};
  const auto right = turned(pair, 1);
  check("turned right", right.width == 1 && right.height == 2 && right.pixels == pair.pixels && turned(right, -1).pixels == pair.pixels);
  check("turned over", turned(pair, 2).pixels == std::vector<std::uint8_t>{2, 2, 2, 2, 1, 1, 1, 1}
                           && turned(pair, 3).pixels == turned(pair, 2).pixels);
  check("there and back", turned(turned(cut, 1), 3).pixels == cut.pixels);
  return failures == 0 ? 0 : 1;
}
