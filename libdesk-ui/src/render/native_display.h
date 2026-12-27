#pragma once

// What GlSharedContext needs of a window system connection.
class NativeDisplaySource {
public:
  virtual ~NativeDisplaySource() = default;

  // The EGL native display (GlSharedContext::initialize converts it).
  [[nodiscard]] virtual void* nativeDisplay() const noexcept = 0;
};
