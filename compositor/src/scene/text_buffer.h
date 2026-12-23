#pragma once

#include <string>
#include <string_view>
#include <utility>

struct wlr_buffer;
struct wlr_scene_buffer;
typedef struct _cairo_surface cairo_surface_t;

namespace andromeda {

  struct TextBufferParams {
    std::string markup; // Pango markup
    std::string font = "monospace 11";
    int maxWidth = 800; // logical pixels (text wrap limit)
    int padding = 14;   // logical pixels on all sides
    double scale = 1.0; // device-pixel scale (ceil of output scale)
    // Logical pixels every wrapped continuation line is indented by, so a wrapped
    // list entry stays under its own text instead of returning to the margin.
    int hangingIndent = 0;
    // One line cut to `maxWidth` with a trailing ellipsis, instead of wrapping.
    bool ellipsize = false;
    // Background colour.
    double bgR = 0.0;
    double bgG = 0.0;
    double bgB = 0.0;
    double bgA = 0.0;
  };

  struct TextBufferResult {
    wlr_buffer* buffer = nullptr; // caller must wlr_buffer_drop after handing to scene
    int logicalWidth = 0;
    int logicalHeight = 0;
  };

  [[nodiscard]] std::string escapeMarkup(std::string_view text);

  // Render Pango-markup text into a Cairo-backed wlr_buffer.
  // Returns a buffer the caller owns (drop after wlr_scene_buffer_create).
  [[nodiscard]] TextBufferResult renderTextBuffer(const TextBufferParams& params);

  // Loads fontconfig and the overview's font sets on the text thread at startup, off the main thread. Without it the
  // first text the compositor draws (the first overview's workspace labels) waits 25-55 ms for them.
  void warmTextRendering();

  // Finishes the queued text jobs and joins the text thread. Call before exit: harfbuzz frees its data in an exit
  // handler that runs before the thread's static destructor, while a job may still use it. No text renders after.
  void stopTextRendering();

  // Wraps a Cairo ARGB32 image surface in a wlr_buffer, taking a reference to it. The caller drops the buffer.
  [[nodiscard]] wlr_buffer* imageBuffer(cairo_surface_t* surface);

  // The image a scene node shows, one that never changes once made. A scene node forgets a drawn image nothing else
  // holds, and setting it again counts as a change; holding it here lets show() leave the node alone.
  class ShownImage {
  public:
    ShownImage() = default;
    ~ShownImage() { reset(); }
    ShownImage(ShownImage&& other) noexcept : m_image(std::exchange(other.m_image, nullptr)) {}
    ShownImage& operator=(ShownImage&& other) noexcept {
      std::swap(m_image, other.m_image);
      return *this;
    }

    void show(wlr_scene_buffer* node, wlr_buffer* image);
    void reset();

  private:
    wlr_buffer* m_image = nullptr;
  };

} // namespace andromeda
