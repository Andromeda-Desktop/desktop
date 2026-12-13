#pragma once

#include <cstdint>
#if defined(__APPLE__)
#include <functional>
#endif

// The platform window that an EGL window surface draws into. The platform layer owns the native objects.
class NativeEglWindow {
public:
  virtual ~NativeEglWindow() = default;

  // Creates the native window on the first call and resizes it after that. Returns the EGLNativeWindowType as a
  // pointer, or nullptr when the platform cannot make the window.
  [[nodiscard]] virtual void* resize(std::uint32_t bufferWidth, std::uint32_t bufferHeight) = 0;
};

#if defined(__APPLE__)
class NativeVideoPlane : public NativeEglWindow {
public:
  virtual void place(int x, int y, int width, int height, float scale) = 0;
  // The UI thread invokes the callback at display refresh, only for visible demand.
  virtual void setFrameCallback(std::function<void(bool exposed)> callback) = 0;
  virtual void requestFrame() = 0;
};
#endif
