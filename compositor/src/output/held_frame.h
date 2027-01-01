#pragma once

#include "motion/desk_motion.h"
#include "output/login_pointer.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

struct wlr_buffer;
struct wlr_output;
struct wlr_renderer;
struct wlr_scene_buffer;
struct wlr_scene_tree;

namespace andromeda {

  // A plane that scanned out on this output's CRTC before the compositor's first commit.
  struct ForeignPlane {
    uint32_t plane = 0;
    uint32_t crtc = 0;
    uint32_t fb = 0;
    unsigned long buffer = 0;   // dmabuf inode: fb ids are reused, so the id alone does not name the buffer
    std::shared_ptr<void> keep; // the open dmabuf; keeps the buffer, and so its inode, from being reused
  };
  // Seconds a cross moves on at `nowMsec`: one refresh on its first step, and a stall as one long frame.
  double crossStep(std::optional<double>& last, double nowMsec);

  // Planes that show a framebuffer on this output's CRTC now; empty for a non-DRM output.
  std::vector<ForeignPlane> foreignPlanes(wlr_output* output);
  // Turns off each plane from `before` that still shows the same framebuffer (libliftoff never touches a plane it did
  // not use, so a console or greeter buffer would stay under the compositor's overlay); returns how many.
  int disableForeignPlanes(wlr_output* output, const std::vector<ForeignPlane>& before);

  // A part of a held frame: `src` of the buffer, shown in `box` of the frame.
  struct HeldLayer {
    wlr_buffer* buffer = nullptr;
    wlr_fbox src{};
    wlr_box box{};
  };

  // The frame a previous DRM master (the greeter) left on this output's CRTC, shown above everything from the first
  // commit until the session shell is ready, then crossed into the desktop (.agent/DESIGN.md "Login transition design").
  class HeldFrame {
  public:
    // Every plane of the frame, drawn into one picture when there are several. Empty when the output is not DRM, its
    // CRTC holds no frame, or a plane of the frame cannot be exported or drawn. `pointer` stays empty when no pointer
    // plane shows there.
    static std::unique_ptr<HeldFrame>
    capture(wlr_output* output, wlr_scene_tree* parent, std::optional<LoginPointer>& pointer);
    // True when the greeter started this session moments ago (ANDROMEDA_LOGIN_HANDOFF = its epoch seconds, at most
    // 15 s old): a TTY start, a restart or a crash recovery never holds the console's frame.
    static bool loginHandoff();
    // A copy of `frame` (a committed output buffer) on the renderer; empty when the copy fails.
    static std::unique_ptr<HeldFrame> copy(wlr_output* output, wlr_renderer* renderer, wlr_buffer* frame, wlr_scene_tree* parent);
    // The layers, lowest first, as one frame of this size; empty when they cannot be drawn.
    static std::unique_ptr<HeldFrame>
    join(wlr_output* output, std::span<const HeldLayer> layers, int width, int height, wlr_scene_tree* parent);
    [[nodiscard]] int bufferWidth() const noexcept { return m_bufferWidth; }
    [[nodiscard]] int bufferHeight() const noexcept { return m_bufferHeight; }
    ~HeldFrame();
    HeldFrame(const HeldFrame&) = delete;
    HeldFrame& operator=(const HeldFrame&) = delete;

    // Places the frame over the output's layout box (logical size).
    void setBox(int x, int y, int width, int height);
    // Starts the cross: opacity 1 -> 0 on `close`; reduced motion fades on `fade_out`.
    void release(bool reducedMotion);
    [[nodiscard]] bool released() const noexcept { return m_released; }
    // Advances the cross; returns false once it settled (the caller then destroys the frame).
    bool step(double seconds);

  private:
    HeldFrame(wlr_scene_buffer* node, int bufferWidth, int bufferHeight);
    static std::unique_ptr<HeldFrame> hold(wlr_buffer* buffer, wlr_scene_tree* parent);
    void apply();

    wlr_scene_buffer* m_node = nullptr;
    int m_bufferWidth = 0;
    int m_bufferHeight = 0;
    int m_x = 0;
    int m_y = 0;
    int m_width = 0;
    int m_height = 0;
    bool m_released = false;
    desk::motion::Spring m_progress;
  };

} // namespace andromeda
