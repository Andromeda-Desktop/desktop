#include "document_input.h"

#include <fstream>
#include <iostream>

namespace fs = std::filesystem;

int main(int argc, char** argv) {
  if (argc != 2) {
    return 2;
  }
  const fs::path folder = argv[1];
  const auto selected = folder / "second image.png";
  const auto first = folder / "first image.png";
  if (!fs::create_directory(folder) || !std::ofstream(first) || !std::ofstream(selected) ||
      !std::ofstream(folder / "other.pdf") || !fs::create_directory(folder / "folder.png")) {
    return 2;
  }
  unsigned calls = 0;
  const auto isImage = [&calls](const fs::path& path) {
    ++calls;
    return path.extension() == ".png";
  };
  const auto single = viewer::DocumentInput::singleFile(selected);
  if (single.path() != selected || !single.imageNeighbours(isImage).empty() || calls != 0) {
    return 1;
  }
  const auto neighbours = viewer::DocumentInput::desktopPath(selected).imageNeighbours(isImage);
#if defined(__linux__)
  if (neighbours != std::vector<fs::path>{first, selected} || calls != 3) {
    return 1;
  }
#else
  if (!neighbours.empty() || calls != 0) {
    return 1;
  }
#endif
  std::cout << "PASS single-file isolation, native neighbour policy\n";
}
