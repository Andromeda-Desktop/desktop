#pragma once

#include "design_tokens.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct wlr_buffer;
struct wlr_output;
struct wlr_scene_buffer;
struct wlr_scene_tree;
typedef struct _cairo_surface cairo_surface_t;

namespace andromeda {

  // The one owner of compositor text. The buffer holds the text at the output's own scale and is one device pixel or
  // less larger than its logical size there, which the scene draws 1:1 at any position (wlr_scene.c, snapped_src_box).
  struct TextBufferParams {
    std::string markup; // Pango markup
    std::string font = "monospace 11";
    int maxWidth = 800; // logical pixels (text wrap limit)
    int padding = 14;   // logical pixels on all sides
    double scale = 1.0; // the output's scale, fractions included
    // Multiplies every font size of `font` and `markup` (appearance.ui_scale).
    double fontScale = 1.0;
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

  // Shows a rendered text or symbol under `parent` at its logical size, taking the buffer over. It takes no input.
  wlr_scene_buffer* addTextNode(wlr_scene_tree* parent, const TextBufferResult& rendered);

  // The scale text and symbols are drawn at for `output`; 1 without one.
  [[nodiscard]] double rasterScale(const wlr_output* output);

  // The device pixels of a buffer that covers `logical` pixels at `scale`: at every position the scene draws it 1:1,
  // cutting at most the last row and column.
  [[nodiscard]] int rasterPixels(double logical, double scale);

  // A Pango font string for a type token, in px so it does not depend on the DPI.
  [[nodiscard]] std::string tokenFont(const Tokens::Type& type, double ui = 1.0);

  // Loads fontconfig and the overview's font sets on the text thread at startup, off the main thread, for each of
  // `scales` (an output's scale times ui_scale). Without it the first text the compositor draws (the first overview's
  // workspace labels) waits 25-55 ms for them.
  void warmTextRendering(std::vector<double> scales);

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
