#pragma once

struct wlr_box;
struct wlr_color_transform;
struct wlr_output;
struct wlr_scene_output;

namespace andromeda {

  // What the magnifier and the held pictures of one output ask of it. Output implements it.
  class OutputFrame {
  public:
    OutputFrame(const OutputFrame&) = delete;
    OutputFrame& operator=(const OutputFrame&) = delete;

    [[nodiscard]] virtual wlr_output* wlr() const = 0;
    [[nodiscard]] virtual wlr_scene_output* sceneOutput() const = 0;
    // Full logical box at the live layout origin, or the last arranged origin while temporarily removed.
    [[nodiscard]] virtual wlr_box layoutBox() const = 0;
    [[nodiscard]] virtual bool hdrActive() const = 0;
    [[nodiscard]] virtual wlr_color_transform* displayTransform(bool hdr) const = 0;
    virtual void applyDirectScanoutConfig() = 0;

  protected:
    OutputFrame() = default;
    ~OutputFrame() = default;
  };

} // namespace andromeda
