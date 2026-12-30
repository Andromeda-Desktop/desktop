#include "render/core/texture_manager.h"
#include "render/scene/terminal_grid_node.h"
#include "tests/test_main.h"

#include <array>
#include <cstdio>

namespace {
  // Takes uploads into no texture, and refuses them while `refuse` is set.
  class Textures final : public TextureManager {
  public:
    bool refuse = false;

    TextureHandle loadFromRgba(const std::uint8_t*, int, int, bool) override { return {}; }
    TextureHandle loadFromRaw(const std::uint8_t*, std::size_t, int, int, int, PixmapFormat, bool) override { return {}; }
    TextureHandle loadFromPixels(const std::uint8_t*, int, int, TextureDataFormat, TextureFilter, bool) override {
      return {};
    }
    TextureHandle createEmpty(int, int, TextureDataFormat, TextureFilter) override { return {}; }
    bool replace(TextureHandle& handle, const std::uint8_t*, int width, int height, TextureDataFormat, TextureFilter,
                 bool) override {
      if (refuse) {
        return false;
      }
      handle = TextureHandle{.id = TextureId{1}, .width = width, .height = height};
      return true;
    }
    bool updateSubImage(TextureHandle&, const std::uint8_t*, int, int, int, int, TextureDataFormat) override {
      return !refuse;
    }
    TextureHandle importDmabuf(const DmabufImage&) override { return {}; }
    void setFilter(TextureId, TextureFilter) override {}
    int submittedWorkFence() override { return -1; }
    void unload(TextureHandle& handle) override { handle = {}; }
    void cleanup() override {}
    void abandonGpuResources() noexcept override {}
    void probeExtensions() override {}
  };

  int g_failures = 0;

  void check(bool ok, const char* what) {
    if (!ok) {
      ++g_failures;
      std::fprintf(stderr, "FAIL %s\n", what);
    }
  }

  void write(TerminalGridNode& grid, char32_t first) {
    std::array<TerminalCell, 4> cells;
    for (std::size_t i = 0; i < cells.size(); ++i) {
      cells[i].codepoint = first + static_cast<char32_t>(i);
      cells[i].fg = 0xFFFFFF;
    }
    grid.setRow(0, cells);
  }
} // namespace

// Two grids on one glyph atlas. One draws a frame without glyphs the driver refused, the other sends them later: the
// first repaints at its next commit.
TEST_MAIN(terminal_grid_upload) {
  Textures textures;
  TerminalGridNode first;
  TerminalGridNode second;
  if (!first.setFont("monospace", 12.0F, 16.0F, 1.0F) || !second.setFont("monospace", 12.0F, 16.0F, 1.0F)) {
    std::fprintf(stderr, "SKIP no monospace font\n");
    return 77;
  }
  first.setGridSize(8, 1);
  second.setGridSize(8, 1);
  write(first, U'a');
  first.commit(textures);
  second.commit(textures);
  check(!first.commitPending() && !second.commitPending(), "both grids are sent");

  write(first, U'p');
  check(first.commitPending(), "new glyphs wait for a commit");
  textures.refuse = true;
  first.commit(textures);
  check(first.uploadFailed(), "a refused upload is reported");
  first.clearDirty();

  textures.refuse = false;
  second.commit(textures);
  check(!second.uploadFailed(), "the other grid sends the glyphs");

  check(first.commitPending(), "the grid that drew without its glyphs still has a commit to make");
  first.commit(textures);
  check(first.selfPaintDirty(), "and that commit repaints it");
  first.clearDirty();
  check(!first.commitPending(), "after which it has nothing left to do");

  if (g_failures == 0) {
    std::puts("ok");
  }
  return g_failures == 0 ? 0 : 1;
}
