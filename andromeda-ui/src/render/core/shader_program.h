#pragma once

#include <GLES2/gl2.h>
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

// A rounded rectangle that cuts draws, in uniform layout.
struct ShaderClip {
  std::array<float, 4> axes{};  // what a step of gl_FragCoord.x, then of gl_FragCoord.y, moves in the rectangle
  std::array<float, 4> box{};   // the point of gl_FragCoord (0, 0) in the rectangle, then its width and height
  std::array<float, 4> radii{}; // tl, tr, br, bl
  bool operator==(const ShaderClip&) const = default;
};

// A positive-sized tile in GL pixel coordinates, with an even origin so derivative quads keep their phase.
struct ShaderClipTile {
  int x = 0, y = 0, width = 0, height = 0;
  [[nodiscard]] bool contains(const ShaderClipTile& other) const noexcept {
    return x <= other.x && y <= other.y && x + width >= other.x + other.width
        && y + height >= other.y + other.height;
  }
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
  // The same with the textures of a ShaderClipMask that built: the product of more clips than kMaxClips.
  static void setClipMask(GLuint texture, GLuint lowTexture, const ShaderClipTile& tile, bool es3);
  [[nodiscard]] static bool hasClips() noexcept;
  // Forget the GL name without deleting it. Used after a robust-context reset, when the
  // program is already invalid and no context is current to delete it from.
  void abandon() noexcept;

  // Frees the driver's shader compiler state if a program compiled since the last call; true when it did.
  static bool releaseCompiler();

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
    bool maskLocated = false;
    GLint count = -1;
    GLint axes = -1;
    GLint boxes = -1;
    GLint radii = -1;
    GLint mask = -1;
    GLint maskLow = -1;
    GLint maskTile = -1;
  };

  GLuint m_program = 0;
  bool m_takesClips = true;
  mutable ClipUniforms m_clips;
};

// The overflow mask retains the coverage product across passes in RGBA8 or paired RGBA4 targets.
// Owns context-local FBOs/VAO; callers must destroy with the owning context current, or abandon on context loss.
class ShaderClipMask {
public:
  ShaderClipMask() = default;
  ~ShaderClipMask();
  ShaderClipMask(const ShaderClipMask&) = delete;
  ShaderClipMask& operator=(const ShaderClipMask&) = delete;

  [[nodiscard]] bool build(std::span<const ShaderClip> clips, const ShaderClipTile& tile, bool es3);
  [[nodiscard]] GLuint texture() const noexcept { return m_result; }
  [[nodiscard]] GLuint lowTexture() const noexcept { return m_resultLow; }
  [[nodiscard]] const ShaderClipTile& tile() const noexcept { return m_tile; }
  [[nodiscard]] std::string_view error() const noexcept { return m_error; }
  // False when the last build failed on what this context can never do.
  [[nodiscard]] bool retryable() const noexcept { return m_retryable; }
  void releaseImages();
  void destroy();
  void abandon() noexcept;

private:
  ShaderProgram m_program;
  std::array<GLuint, 4> m_textures{};
  std::array<GLuint, 4> m_fbos{};
  GLuint m_vbo = 0;
  GLuint m_vao = 0;
  GLuint m_result = 0, m_resultLow = 0;
  bool m_nibbles = false;
  int m_width = 0, m_height = 0;
  ShaderClipTile m_tile;
  std::string_view m_error;
  bool m_retryable = true;
};
