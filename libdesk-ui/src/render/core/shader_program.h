#pragma once

#include <GLES2/gl2.h>
#include <EGL/egl.h>
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>

// A rounded rectangle that cuts draws, in uniform layout.
struct ShaderClip {
  std::array<float, 4> axes{};  // what a step of gl_FragCoord.x, then of gl_FragCoord.y, moves in the rectangle
  std::array<float, 4> box{};   // the point of gl_FragCoord (0, 0) in the rectangle, then its width and height
  std::array<float, 4> radii{}; // tl, tr, br, bl
  bool operator==(const ShaderClip&) const = default;
};

class ShaderProgram {
public:
  static constexpr std::size_t kMaxClips = 3;

  ShaderProgram() = default;
  ~ShaderProgram();

  ShaderProgram(const ShaderProgram&) = delete;
  ShaderProgram& operator=(const ShaderProgram&) = delete;

  ShaderProgram(ShaderProgram&& other) noexcept;
  ShaderProgram& operator=(ShaderProgram&& other) noexcept;

  // Ignore: the program draws only while hasClips() is false, and its shader has no clip code to run per pixel.
  enum class Clips : std::uint8_t { Cut, Ignore };
  void create(const char* vertexSource, const char* fragmentSource, Clips clips = Clips::Cut);
  void destroy();
  // Binds the program with the clips of the last setClips().
  void use() const;
  // What every program draws from now on lands only inside all of these (kMaxClips at most), with antialiased edges.
  // For blend modes that leave the target alone where the shader writes 0.
  static void setClips(std::span<const ShaderClip> clips);
  [[nodiscard]] static bool hasClips() noexcept;
  // Forget the GL name without deleting it. Used after a robust-context reset, when the
  // program is already invalid and no context is current to delete it from.
  void abandon() noexcept;

  // Frees the driver's shader compiler state if a program compiled since the last call; true when it did.
  static bool releaseCompiler();

  // Only registered EGL contexts can adopt preloaded programs from a verified share group.
  static void registerPreloadContext(EGLDisplay display, EGLContext context, EGLContext share);
  static void unregisterPreloadContext(EGLDisplay display, EGLContext context, bool retireGroup);

  // Loads, into the current context, the cached programs that appId created before its last first frame. A later
  // create() of the same sources, in a context that shares with this one, adopts the loaded program. Runs off the
  // main thread; started() runs once create() would wait for the loads, and no create() may run before it.
  static void preloadCached(const std::string& appId, const std::function<void()>& started);
  // Saves which cached programs were created up to now as the preload list of the preloadCached() app.
  static void saveUsedForPreload();

  [[nodiscard]] bool isValid() const noexcept;
  [[nodiscard]] GLuint id() const noexcept;

private:
  struct ClipUniforms {
    std::uint64_t revision = 0; // of the clips the program holds; 0: none, as after linking
    bool located = false;
    GLint count = -1;
    GLint axes = -1;
    GLint boxes = -1;
    GLint radii = -1;
  };

  GLuint m_program = 0;
  bool m_takesClips = true;
  mutable ClipUniforms m_clips;
};
