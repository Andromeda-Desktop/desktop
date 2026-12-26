#include "scene/text_buffer.h"

#include "check.h"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" {
#include <wlr/types/wlr_buffer.h>
}

namespace {

  // The pixels of a line cut to a width that are not background: 0 when the text was drawn outside its buffer.
  int inkOf(const std::string& text) {
    const andromeda::TextBufferResult rendered = andromeda::renderTextBuffer({
        .markup = "<span foreground='#ffffff'>" + andromeda::escapeMarkup(text) + "</span>",
        .font = "sans 14px",
        .maxWidth = 280,
        .padding = 0,
        .ellipsize = true,
    });
    int ink = 0;
    void* data = nullptr;
    uint32_t format = 0;
    size_t stride = 0;
    if (rendered.buffer != nullptr
        && wlr_buffer_begin_data_ptr_access(rendered.buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format, &stride)) {
      for (int y = 0; y < rendered.buffer->height; ++y) {
        const auto* row = static_cast<const uint8_t*>(data) + static_cast<size_t>(y) * stride;
        for (int x = 0; x < rendered.buffer->width; ++x) {
          ink += row[static_cast<size_t>(x) * 4 + 3] != 0 ? 1 : 0;
        }
      }
      wlr_buffer_end_data_ptr_access(rendered.buffer);
    }
    if (rendered.buffer != nullptr) {
      wlr_buffer_drop(rendered.buffer);
    }
    return ink;
  }

} // namespace

ANDROMEDA_TEST(aRightToLeftLineIsDrawnInsideItsBuffer) {
  CHECK(inkOf("Work") > 0);
  CHECK(inkOf("שלום עולם") > 0);
  CHECK(inkOf("مرحبا بالعالم") > 0);
}

int main() {
  const int result = RUN_TESTS();
  andromeda::stopTextRendering();
  return result;
}
