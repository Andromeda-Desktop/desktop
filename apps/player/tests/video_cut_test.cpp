#include "video_cut.h"

#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>

// video_cut_test OUT FILE FROM TO [FILE FROM TO...]: joins the parts, says how many seconds were copied and made again.
// VIEWS has one view for each part: turns:left:top:width:height, with a space between two.
int main(int argc, char** argv) {
  std::vector<video_cut::Part> parts;
  for (int i = 2; i + 2 < argc; i += 3) {
    parts.push_back({.file = argv[i], .from = std::atof(argv[i + 1]), .to = std::atof(argv[i + 2])});
  }
  if (argc < 5) {
    return EXIT_FAILURE;
  }
  std::istringstream views(std::getenv("VIEWS") != nullptr ? std::getenv("VIEWS") : "");
  std::string text;
  for (std::size_t i = 0; i < parts.size() && views >> text; ++i) {
    video_cut::View& view = parts[i].view;
    if (std::sscanf(text.c_str(), "%d:%lf:%lf:%lf:%lf", &view.turns, &view.left, &view.top, &view.width, &view.height) != 5) {
      return EXIT_FAILURE;
    }
  }
  const std::atomic<bool> stop{std::getenv("STOPPED") != nullptr};
  double last = 0.0;
  bool rises = true;
  const auto progress = [&](double part) {
    rises = rises && part >= last && part <= 1.0;
    last = part;
  };
  const video_cut::Result result = video_cut::write(parts, argv[1], progress, stop);
  if (result.error != video_cut::Error::None || !rises) {
    std::fprintf(stderr, "error %d: %s\n", static_cast<int>(result.error), rises ? result.detail.c_str() : "the progress goes back");
    return static_cast<int>(result.error) + 1;
  }
  std::printf("%.3f %.3f\n", result.copied, result.made);
  return EXIT_SUCCESS;
}
