#pragma once

#include "render/backend/video_frame_schedule.h"

#include <EGL/egl.h>
#include <cstdint>
#include <memory>

class GlSharedContext;
class MpvPlayer;
class NativeVideoPlane;
class Surface;
struct mpv_render_context;

// Private ANGLE context and a Cocoa Metal layer below the transparent Player controls.
class VideoSurface {
public:
  VideoSurface(GlSharedContext& gl, MpvPlayer& player);
  ~VideoSurface();
  VideoSurface(const VideoSurface&) = delete;
  VideoSurface& operator=(const VideoSurface&) = delete;

  bool initialize(Surface& parent);
  bool reparent(Surface& parent);
  [[nodiscard]] bool owns(const Surface& parent) const noexcept { return m_parent == &parent; }
  void setGeometry(std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height, float scale);

private:
  struct FrameWake;
  static void onUpdate(void* context);
  void render();
  void retryDraw();
  bool attach(Surface& parent);

  GlSharedContext& m_gl;
  MpvPlayer& m_player;
  std::unique_ptr<NativeVideoPlane> m_plane;
  const Surface* m_parent = nullptr; // Identity of the attached view, never dereferenced.
  std::shared_ptr<FrameWake> m_wake;
  EGLConfig m_config = nullptr;
  EGLSurface m_surface = EGL_NO_SURFACE;
  EGLSurface m_cleanupSurface = EGL_NO_SURFACE;
  EGLContext m_context = EGL_NO_CONTEXT;
  mpv_render_context* m_render = nullptr;
  int m_width = 0;
  int m_height = 0;
  VideoRedraw m_redraw;
  bool m_reportedFirstFrame = false;
};
