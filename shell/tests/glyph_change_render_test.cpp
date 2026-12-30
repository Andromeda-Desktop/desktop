// A symbol that changes in place repaints whole. Every symbol of our own set measures as the same square, so a change
// moves no bounds. Terminal's sidebar showed it: a session went from "done" (circle-check) to "running" (player-play),
// the new status line repainted the right half of the symbol, and the left half of the old one stayed in the buffer.
#include "render/core/renderer.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/glyph.h"
#include "ui/controls/status_row.h"

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

  constexpr std::uint32_t kW = 240;
  constexpr std::uint32_t kH = 48;

  using Pixels = std::vector<std::uint8_t>;

  class Stage {
  public:
    Stage(RenderContext& context, std::unique_ptr<Node> content) : m_context(context) {
      m_target.createOffscreen(context);
      m_target.setContentScale(1.0F);
      m_target.setLogicalSize(kW, kH);
      m_target.resize(kW, kH);
      m_root.setSize(kW, kH);
      m_content = m_root.addChild(std::move(content));
    }
    ~Stage() { m_target.destroy(); }

    // The next frame as a window draws it: only what changed.
    Pixels frame() {
      m_content->arrange(m_target.renderer(), {.x = 0.0F, .y = 0.0F, .width = kW, .height = kH});
      (void)m_context.renderScene(m_target, &m_root);
      m_root.clearDirty(); // as Surface does after a frame
      return read();
    }
    // The same scene painted from nothing.
    Pixels whole() {
      m_target.forgetPixels();
      TEST_CHECK(m_context.renderScene(m_target, &m_root));
      m_root.clearDirty();
      return read();
    }

  private:
    Pixels read() {
      Pixels pixels(std::size_t{kW} * kH * 4);
      TEST_CHECK(m_context.readPixels(m_target, pixels));
      return pixels;
    }

    RenderContext& m_context;
    RenderTarget m_target;
    Node m_root;
    Node* m_content = nullptr;
  };

  // Raw RGBA of a frame, for before and after pictures.
  void save(const Pixels& pixels, const std::string& name) {
    if (const char* dir = std::getenv("GLYPH_CHANGE_SHOTS"); dir != nullptr) {
      std::ofstream(std::string(dir) + "/" + name + ".rgba", std::ios::binary)
          .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    }
  }

} // namespace

TEST_MAIN(glyph_change_render) {
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);

  {
    auto row = std::make_unique<StatusRow>(1.0F);
    StatusRow* session = row.get();
    session->setData({.symbol = "circle-check", .name = "~/projects", .status = "done · make", .selected = true});
    Stage stage(context, std::move(row));
    const Pixels done = stage.frame();
    session->setData({.symbol = "player-play", .name = "~/projects", .status = "running · make", .selected = true});
    const Pixels running = stage.frame();
    const Pixels want = stage.whole();
    save(done, "row-done");
    save(running, "row-running");
    save(want, "row-running-whole");
    TEST_CHECK(done != want);
    TEST_CHECK(running == want);
  }
  {
    // Alone, with nothing beside it that repaints.
    auto glyph = std::make_unique<Glyph>();
    Glyph* symbol = glyph.get();
    TEST_CHECK(symbol->setGlyph("circle-check"));
    Stage stage(context, std::move(glyph));
    const Pixels before = stage.frame();
    TEST_CHECK(symbol->setGlyph("player-play"));
    const Pixels after = stage.frame();
    const Pixels want = stage.whole();
    TEST_CHECK(before != want);
    TEST_CHECK(after == want);
  }

  context.cleanup();
  shared.cleanup();
  return 0;
}
