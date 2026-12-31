#include "render/core/shader_program.h"

#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "render/core/startup_metrics.h"
#include "render/programs/smooth_corner_glsl.h"

#include <GLES3/gl3.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

  constexpr std::string_view kMaskDecodeGlsl = R"(
float clip_mask_decode(vec4 rgba) {
    vec4 b = floor(rgba * 255.0 + 0.5);
    if (b.r == 0.0) return 0.0;
    float mant = dot(b.gba, vec3(65536.0, 256.0, 1.0));
    float e = b.r - 151.0;
    float half_e = floor(e * 0.5);
    // Split the scale so even the smallest float need not form an overflowing reciprocal exponent.
    return (1.0 + mant / 8388608.0) * exp2(half_e) * exp2(e - half_e);
}
)";

  constexpr std::string_view kClipGlsl = R"(
#ifndef CLIP_COORD_X
#define CLIP_COORD_X gl_FragCoord.x
#define CLIP_COORD_Y gl_FragCoord.y
#endif
uniform int u_clip_count;
uniform vec4 u_clip_axes[3];
uniform vec4 u_clip_boxes[3];
uniform vec4 u_clip_radii[3];
#if CLIP_MASK_SUPPORTED
uniform highp sampler2D u_clip_mask;
uniform highp sampler2D u_clip_mask_low;
uniform highp vec4 u_clip_mask_tile;
#endif

float clip_coverage(vec4 axes, vec4 box, vec4 radii) {
    vec2 half_size = box.zw * 0.5;
    vec2 centered = axes.xy * CLIP_COORD_X + axes.zw * CLIP_COORD_Y + box.xy - half_size;
    float r = centered.x < 0.0
        ? (centered.y < 0.0 ? radii.x : radii.w)
        : (centered.y < 0.0 ? radii.y : radii.z);
    float d = clip_rounded_box(centered, half_size, min(r, min(half_size.x, half_size.y)));
    float pixel_width = max(length(vec2(dFdx(d), dFdy(d))), 1e-5);
    return clamp(0.5 - d / pixel_width, 0.0, 1.0);
}

void main() {
    float coverage = 1.0;
    if (u_clip_count > 0) {
        coverage = clip_coverage(u_clip_axes[0], u_clip_boxes[0], u_clip_radii[0]);
        if (u_clip_count > 1) {
            coverage *= clip_coverage(u_clip_axes[1], u_clip_boxes[1], u_clip_radii[1]);
        }
        if (u_clip_count > 2) {
            coverage *= clip_coverage(u_clip_axes[2], u_clip_boxes[2], u_clip_radii[2]);
        }
#if CLIP_MASK_SUPPORTED
    } else if (u_clip_count == -1 || u_clip_count == -3) {
        vec2 local = gl_FragCoord.xy - u_clip_mask_tile.xy;
        if (any(lessThan(local, vec2(0.0))) || any(greaterThanEqual(local, u_clip_mask_tile.zw))) {
            coverage = 0.0;
        } else {
            vec2 uv = local / u_clip_mask_tile.zw;
            vec4 encoded = texture2D(u_clip_mask, uv);
            if (u_clip_count == -3) {
                vec4 hi = floor(encoded * 15.0 + 0.5);
                vec4 lo = floor(texture2D(u_clip_mask_low, uv) * 15.0 + 0.5);
                encoded = (hi * 16.0 + lo) / 255.0;
            }
            coverage = clip_mask_decode(encoded);
        }
#endif
    }
    unclipped_main();
    gl_FragColor *= coverage;
}
)";

  bool liveClipMaskCapabilities() {
    GLint units = 0, precision = 0;
    std::array<GLint, 2> range{};
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
    glGetShaderPrecisionFormat(GL_FRAGMENT_SHADER, GL_HIGH_FLOAT, range.data(), &precision);
    // The exponent/mantissa packing represents all highp values from compliant minimum-precision ES2 through
    // float32, including subnormals. It is not a float64 encoding.
    return units >= 8 && precision >= 16 && precision <= 23 && range[0] >= 62 && range[0] <= 127 && range[1] >= 62;
  }

  // Like the existing renderer capability check, cache for the process's GPU; the rare path also checks the
  // actual current context before allocating; a nonconforming fragment precision never compiles the decoder.
  bool clipMaskSupported() {
    static const bool supported = liveClipMaskCapabilities();
    return supported;
  }

  // fragmentSource with its main() run inside one that cuts the result to the clips of setClips(). The corners are
  // those of the rect program, so a clip lines up with the shape drawn under it. They are worked out in highp: in the
  // mediump of a program such as the terminal's, a long side is too large a number and its pixels come out thinner.
  std::string clippedFragment(std::string_view fragmentSource) {
    std::string src = "#extension GL_OES_standard_derivatives : enable\n#define main unclipped_main\n";
    src += fragmentSource;
    src += std::format(
        "\n#undef main\n#undef CORNER_SMOOTHING\n#define CORNER_SMOOTHING {:.4f}\n"
        "#define smooth_rounded_box clip_rounded_box\nprecision highp float;\n",
        Tokens::radiusSmoothing
    );
    src += smooth_corner::kGlsl;
    if (clipMaskSupported()) {
      src += "#define CLIP_MASK_SUPPORTED 1\n";
      src += kMaskDecodeGlsl;
    } else {
      src += "#define CLIP_MASK_SUPPORTED 0\n";
    }
    src += kClipGlsl;
    return src;
  }

  // The clips of setClips(), one array per uniform.
  std::array<std::array<float, 4>, ShaderProgram::kMaxClips> g_clipAxes;
  std::array<std::array<float, 4>, ShaderProgram::kMaxClips> g_clipBoxes;
  std::array<std::array<float, 4>, ShaderProgram::kMaxClips> g_clipRadii;
  GLsizei g_clipCount = 0;
  std::uint64_t g_clipRevision = 0; // 0 without clips, else unique to one setClips()
  std::uint64_t g_lastClipRevision = 0;
  GLuint g_clipMask = 0, g_clipMaskLow = 0;
  bool g_clipMaskEs3 = false;
  std::array<float, 4> g_clipMaskTile{};
  constexpr GLint kClipMaskUnit = 7, kClipMaskLowUnit = 6; // source textures use units 0–4

  constexpr char kMaskVertex[] = R"(
attribute vec2 a_position;
void main() { gl_Position = vec4(a_position, 0.0, 1.0); }
)";

  std::string maskFragment() {
    std::string src = "#extension GL_OES_standard_derivatives : enable\nprecision highp float;\n";
    src += std::format("#define CORNER_SMOOTHING {:.4f}\n#define smooth_rounded_box clip_rounded_box\n",
                       Tokens::radiusSmoothing);
    src += smooth_corner::kGlsl;
    src += kMaskDecodeGlsl;
    src += R"(
uniform highp vec2 u_mask_origin;
uniform highp vec2 u_mask_size;
uniform highp sampler2D u_previous;
uniform highp sampler2D u_previous_low;
uniform int u_has_previous;
uniform int u_nibbles;
uniform int u_output_low;
#define CLIP_MASK_SUPPORTED 0
#define CLIP_COORD_X (gl_FragCoord.x + u_mask_origin.x)
#define CLIP_COORD_Y (gl_FragCoord.y + u_mask_origin.y)
)";
    src += kClipGlsl.substr(0, kClipGlsl.find("void main()"));
    src += R"(
vec4 encode_coverage(float v) {
    if (v <= 0.0) return vec4(0.0);
    float e = floor(log2(v));
    float half_e = floor(-e * 0.5);
    float m = v * exp2(half_e) * exp2(-e - half_e);
    if (m < 1.0) { m *= 2.0; e -= 1.0; }
    else if (m >= 2.0) { m *= 0.5; e += 1.0; }
    float exponent = e + 151.0;
    float mant = floor((m - 1.0) * 8388608.0);
    float hi = floor(mant / 65536.0);
    float mid = floor((mant - hi * 65536.0) / 256.0);
    float lo = mant - hi * 65536.0 - mid * 256.0;
    return vec4(exponent, hi, mid, lo) / 255.0;
}
void main() {
    float coverage = 1.0;
    if (u_has_previous != 0) {
        vec2 uv = gl_FragCoord.xy / u_mask_size;
        vec4 encoded = texture2D(u_previous, uv);
        if (u_nibbles != 0) {
            vec4 hi = floor(encoded * 15.0 + 0.5);
            vec4 lo = floor(texture2D(u_previous_low, uv) * 15.0 + 0.5);
            encoded = (hi * 16.0 + lo) / 255.0;
        }
        coverage = clip_mask_decode(encoded);
    }
    if (u_clip_count > 0) coverage *= clip_coverage(u_clip_axes[0], u_clip_boxes[0], u_clip_radii[0]);
    if (u_clip_count > 1) coverage *= clip_coverage(u_clip_axes[1], u_clip_boxes[1], u_clip_radii[1]);
    if (u_clip_count > 2) coverage *= clip_coverage(u_clip_axes[2], u_clip_boxes[2], u_clip_radii[2]);
    vec4 encoded = encode_coverage(coverage);
    if (u_nibbles != 0) {
        vec4 bytes = floor(encoded * 255.0 + 0.5);
        vec4 hi = floor(bytes / 16.0);
        encoded = (u_output_low != 0 ? bytes - hi * 16.0 : hi) / 15.0;
    }
    gl_FragColor = encoded;
}
)";
    return src;
  }

  // Linked programs on disk: Mesa's own cache keeps only the GPU code, so the GLSL compile and link still run
  // at every start without this. The driver rejects a stale or corrupt binary (build id, CRC); create() then compiles.
  struct BinaryCache {
    std::filesystem::path dir;
    std::string driver; // GL_RENDERER and GL_VERSION: part of each key
  };

  std::optional<BinaryCache> probeBinaryCache() {
    const auto* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    if (version == nullptr || renderer == nullptr || !std::string_view(version).starts_with("OpenGL ES 3")) {
      return std::nullopt;
    }
    GLint formats = 0;
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);
    const std::filesystem::path base = xdg::cacheHome();
    if (formats <= 0 || base.empty()) {
      return std::nullopt;
    }
    return BinaryCache{.dir = base / "andromeda" / "gl-programs", .driver = std::string(renderer) + '\n' + version};
  }

  // Held by preloadCached() while it loads; create() takes it before it reads the preloaded programs.
  std::mutex g_preloadMutex;
  std::string g_preloadAppId;
  std::unordered_map<std::string, GLuint> g_preloaded; // binary file name -> loaded program
  std::vector<std::string> g_used; // binary file names created up to the first frame of the preloadCached() app

  std::filesystem::path preloadListPath(const std::filesystem::path& dir, const std::string& appId) {
    return dir / ("preload-" + appId);
  }

  const std::optional<BinaryCache>& binaryCache() {
    static const std::optional<BinaryCache> cache = probeBinaryCache();
    return cache;
  }

  std::filesystem::path binaryPath(const BinaryCache& cache, const char* vertexSource, const char* fragmentSource) {
    std::uint64_t hash = 14695981039346656037ULL; // FNV-1a 64
    for (const std::string_view part : {std::string_view(vertexSource), std::string_view(fragmentSource),
                                        std::string_view(cache.driver)}) {
      for (const char c : part) {
        hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
      }
      hash = (hash ^ 0xffU) * 1099511628211ULL; // part separator
    }
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx.bin", static_cast<unsigned long long>(hash));
    return cache.dir / name;
  }

  bool useBinary(GLuint program, GLenum format, std::span<const char> binary) {
    glProgramBinary(program, format, binary.data(), static_cast<GLsizei>(binary.size()));
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked == GL_FALSE) {
      while (glGetError() != GL_NO_ERROR) {
      }
    }
    return linked == GL_TRUE;
  }

  // Counts as use for the shell's cache limits, also where the file system records no access times (noatime).
  void markUsed(const std::filesystem::path& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || std::time(nullptr) - std::max(st.st_atime, st.st_mtime) <= 24 * 60 * 60) {
      return;
    }
    const std::array<timespec, 2> times{timespec{.tv_sec = 0, .tv_nsec = UTIME_NOW},
                                        timespec{.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
    if (::utimensat(AT_FDCWD, path.c_str(), times.data(), 0) != 0) {
      static constexpr Logger kLog("shader-cache");
      kLog.debug("cannot set the access time of {}", path.string());
    }
  }

  // File layout: the GLenum binary format, then the driver's blob.
  bool loadBinary(GLuint program, const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<char> data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    GLenum format = 0;
    if (data.size() <= sizeof(format)) {
      return false;
    }
    std::memcpy(&format, data.data(), sizeof(format));
    markUsed(path);
    return useBinary(program, format, std::span(data).subspan(sizeof(format)));
  }

  // Returns the program to use: one loaded from the saved binary, because Mesa keeps about 2 MiB of compiler data with
  // a program it compiled; `program` when that fails.
  GLuint saveBinary(GLuint program, const std::filesystem::path& path) {
    GLint length = 0;
    glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &length);
    if (length <= 0) {
      return program;
    }
    GLenum format = 0;
    std::vector<char> data(sizeof(format) + static_cast<std::size_t>(length));
    GLsizei written = 0;
    glGetProgramBinary(program, length, &written, &format, data.data() + sizeof(format));
    if (written <= 0) {
      return program;
    }
    std::memcpy(data.data(), &format, sizeof(format));
    const auto binary = std::span(data).subspan(sizeof(format), static_cast<std::size_t>(written));
    if (const GLuint loaded = glCreateProgram(); loaded != 0) {
      const bool usable = useBinary(loaded, format, binary);
      glDeleteProgram(usable ? program : loaded);
      program = usable ? loaded : program;
    }
    andromeda::writeFileAsync(path, std::string(data.data(), sizeof(format) + static_cast<std::size_t>(written)));
    return program;
  }

  GLuint compileShader(GLenum type, const char* source) {
    const GLuint shader = glCreateShader(type);
    if (shader == 0) {
      throw std::runtime_error("glCreateShader failed");
    }

    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);

    GLint compiled = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled == GL_FALSE) {
      GLint logLength = 0;
      glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &logLength);
      std::string log(static_cast<std::size_t>(std::max(logLength, 1)), '\0');
      glGetShaderInfoLog(shader, logLength, nullptr, log.data());
      glDeleteShader(shader);
      throw std::runtime_error("shader compilation failed: " + log);
    }

    return shader;
  }

  // glCompileShader since the last releaseCompiler on this thread's context.
  thread_local bool g_compilerUsed = false;

} // namespace

bool ShaderProgram::releaseCompiler() {
  if (!g_compilerUsed) {
    return false;
  }
  // Mesa frees its GLSL builtin library here (~6 MiB) and rebuilds it on the next compile.
  glReleaseShaderCompiler();
  g_compilerUsed = false;
  return true;
}

ShaderProgram::~ShaderProgram() { destroy(); }

ShaderProgram::ShaderProgram(ShaderProgram&& other) noexcept
    : m_program(std::exchange(other.m_program, 0)), m_takesClips(other.m_takesClips),
      m_clips(std::exchange(other.m_clips, {})) {}

ShaderProgram& ShaderProgram::operator=(ShaderProgram&& other) noexcept {
  if (this == &other) {
    return *this;
  }

  destroy();
  m_program = std::exchange(other.m_program, 0);
  m_takesClips = other.m_takesClips;
  m_clips = std::exchange(other.m_clips, {});
  return *this;
}

void ShaderProgram::use() const {
  glUseProgram(m_program);
  if (!m_takesClips) {
    return;
  }
  if (!m_clips.maskLocated && clipMaskSupported()) {
    // Samplers of unlike types cannot share a unit even when a branch is inactive.
    m_clips.maskLocated = true;
    m_clips.mask = glGetUniformLocation(m_program, "u_clip_mask");
    m_clips.maskLow = glGetUniformLocation(m_program, "u_clip_mask_low");
    m_clips.maskTile = glGetUniformLocation(m_program, "u_clip_mask_tile");
    glUniform1i(m_clips.mask, kClipMaskUnit);
    glUniform1i(m_clips.maskLow, kClipMaskLowUnit);
  }
  if (m_clips.revision != g_clipRevision) {
    if (!m_clips.located) {
      m_clips.located = true;
      m_clips.count = glGetUniformLocation(m_program, "u_clip_count");
      m_clips.axes = glGetUniformLocation(m_program, "u_clip_axes");
      m_clips.boxes = glGetUniformLocation(m_program, "u_clip_boxes");
      m_clips.radii = glGetUniformLocation(m_program, "u_clip_radii");
    }
    m_clips.revision = g_clipRevision;
    glUniform1i(m_clips.count, g_clipCount);
    if (g_clipCount > 0) {
      glUniform4fv(m_clips.axes, g_clipCount, g_clipAxes[0].data());
      glUniform4fv(m_clips.boxes, g_clipCount, g_clipBoxes[0].data());
      glUniform4fv(m_clips.radii, g_clipCount, g_clipRadii[0].data());
    } else if (g_clipCount == -1 || g_clipCount == -3) {
      glUniform4fv(m_clips.maskTile, 1, g_clipMaskTile.data());
    }
  }
  if (g_clipCount == -1 || g_clipCount == -3) {
    // Only the overflow path touches the reserved texture unit. Preserve the caller's active selector.
    GLint active = GL_TEXTURE0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glActiveTexture(GL_TEXTURE0 + kClipMaskUnit);
    glBindTexture(GL_TEXTURE_2D, g_clipMask);
    if (g_clipMaskEs3) {
      glBindSampler(kClipMaskUnit, 0);
    }
    if (g_clipCount == -3) {
      glActiveTexture(GL_TEXTURE0 + kClipMaskLowUnit);
      glBindTexture(GL_TEXTURE_2D, g_clipMaskLow);
      if (g_clipMaskEs3) glBindSampler(kClipMaskLowUnit, 0);
    }
    glActiveTexture(static_cast<GLenum>(active));
  }
}

bool ShaderProgram::hasClips() noexcept { return g_clipCount != 0; }

void ShaderProgram::setClips(std::span<const ShaderClip> clips) {
  const std::size_t count = std::min(clips.size(), kMaxClips);
  for (std::size_t i = 0; i < count; ++i) {
    g_clipAxes[i] = clips[i].axes;
    g_clipBoxes[i] = clips[i].box;
    g_clipRadii[i] = clips[i].radii;
  }
  g_clipMask = g_clipMaskLow = 0;
  g_clipCount = static_cast<GLsizei>(count);
  g_clipRevision = count == 0 ? 0 : ++g_lastClipRevision;
}

void ShaderProgram::setClipMask(GLuint texture, GLuint lowTexture, const ShaderClipTile& tile, bool es3) {
  g_clipMask = texture;
  g_clipMaskLow = lowTexture;
  g_clipMaskEs3 = es3;
  g_clipMaskTile = {static_cast<float>(tile.x), static_cast<float>(tile.y),
                   static_cast<float>(tile.width), static_cast<float>(tile.height)};
  g_clipCount = lowTexture != 0 ? -3 : -1;
  g_clipRevision = ++g_lastClipRevision;
}

void ShaderProgram::create(const char* vertexSource, const char* source, Clips clips) {
  destroy();
  m_takesClips = clips == Clips::Cut;
  const std::string clipped = m_takesClips ? clippedFragment(source) : std::string{};
  const char* const fragmentSource = m_takesClips ? clipped.c_str() : source;
  const auto buildStart = std::chrono::steady_clock::now();
  const std::lock_guard lock(g_preloadMutex);
  const std::optional<BinaryCache>& cache = binaryCache();
  std::filesystem::path cached;
  if (cache.has_value()) {
    cached = binaryPath(*cache, vertexSource, fragmentSource);
    std::string name = cached.filename().string();
    if (const auto it = g_preloaded.find(name); it != g_preloaded.end()) {
      m_program = it->second;
      g_preloaded.erase(it);
      if (!g_preloadAppId.empty()) {
        g_used.push_back(std::move(name));
      }
      startup_metrics::recordProgramPreloaded();
      return;
    }
    if (!g_preloadAppId.empty()) {
      g_used.push_back(std::move(name));
    }
    m_program = glCreateProgram();
    if (m_program != 0 && loadBinary(m_program, cached)) {
      startup_metrics::recordProgramBuild(
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - buildStart).count()
      );
      return;
    }
    destroy();
  }

  g_compilerUsed = true;
  const GLuint vertexShader = compileShader(GL_VERTEX_SHADER, vertexSource);
  GLuint fragmentShader = 0;
  try {
    fragmentShader = compileShader(GL_FRAGMENT_SHADER, fragmentSource);
  } catch (...) {
    glDeleteShader(vertexShader);
    throw;
  }

  m_program = glCreateProgram();
  if (m_program == 0) {
    glDeleteShader(vertexShader);
    glDeleteShader(fragmentShader);
    throw std::runtime_error("glCreateProgram failed");
  }

  glAttachShader(m_program, vertexShader);
  glAttachShader(m_program, fragmentShader);
  if (cache.has_value()) {
    glProgramParameteri(m_program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
  }
  glLinkProgram(m_program);

  // An attached shader stays alive after glDeleteShader; Mesa keeps its NIR (~0.5 MiB each).
  glDetachShader(m_program, vertexShader);
  glDetachShader(m_program, fragmentShader);
  glDeleteShader(vertexShader);
  glDeleteShader(fragmentShader);

  GLint linked = 0;
  glGetProgramiv(m_program, GL_LINK_STATUS, &linked);
  if (linked == GL_FALSE) {
    GLint logLength = 0;
    glGetProgramiv(m_program, GL_INFO_LOG_LENGTH, &logLength);
    std::string log(static_cast<std::size_t>(std::max(logLength, 1)), '\0');
    glGetProgramInfoLog(m_program, logLength, nullptr, log.data());
    destroy();
    throw std::runtime_error("shader link failed: " + log);
  }
  if (cache.has_value()) {
    m_program = saveBinary(m_program, cached);
  }
  startup_metrics::recordProgramBuild(
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - buildStart).count()
  );
}

void ShaderProgram::preloadCached(const std::string& appId, const std::function<void()>& started) {
  const std::lock_guard lock(g_preloadMutex);
  started();
  const std::optional<BinaryCache>& cache = binaryCache();
  if (!cache.has_value()) {
    return;
  }
  g_preloadAppId = appId;
  const std::filesystem::path listPath = preloadListPath(cache->dir, appId);
  std::ifstream list(listPath);
  markUsed(listPath);
  for (std::string name; std::getline(list, name);) {
    if (name.empty() || name.find('/') != std::string::npos || g_preloaded.contains(name)) {
      continue;
    }
    const GLuint program = glCreateProgram();
    if (program != 0 && loadBinary(program, cache->dir / name)) {
      g_preloaded.emplace(std::move(name), program);
    } else if (program != 0) {
      glDeleteProgram(program);
    }
  }
  // Another context of the share group uses these programs next.
  glFlush();
}

void ShaderProgram::saveUsedForPreload() {
  const std::lock_guard lock(g_preloadMutex);
  // Checked before binaryCache(): its first call needs a current context, which a process that never preloads may
  // not have here.
  if (g_preloadAppId.empty() || !binaryCache().has_value()) {
    return;
  }
  const std::filesystem::path path = preloadListPath(binaryCache()->dir, g_preloadAppId);
  std::string content;
  for (const std::string& name : g_used) {
    content += name + '\n';
  }
  g_preloadAppId.clear();
  g_used.clear();
  // Programs no window took stay in the root context until it goes; a graphics reset must never hand them out.
  g_preloaded.clear();
  std::ifstream current(path);
  if (std::string(std::istreambuf_iterator<char>(current), std::istreambuf_iterator<char>()) == content) {
    return;
  }
  andromeda::writeFileAsync(path, std::move(content));
}

void ShaderProgram::destroy() {
  if (m_program != 0) {
    glDeleteProgram(m_program);
    abandon();
  }
}

void ShaderProgram::abandon() noexcept {
  m_program = 0;
  m_clips = {};
}

bool ShaderProgram::isValid() const noexcept { return m_program != 0; }

GLuint ShaderProgram::id() const noexcept { return m_program; }

namespace {
  // Mask passes are an implementation detail of one draw. Restore current target and all GL state touched by
  // this path, including separate ES3 read/draw bindings and the ES2 attribute when no private VAO is available.
  class ClipMaskState {
  public:
    explicit ClipMaskState(bool es3) : m_es3(es3) {
      glGetIntegerv(GL_CURRENT_PROGRAM, &m_program);
      glGetIntegerv(GL_FRAMEBUFFER_BINDING, &m_drawFramebuffer);
      glGetIntegerv(GL_VIEWPORT, m_viewport.data());
      glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &m_arrayBuffer);
      glGetIntegerv(GL_ACTIVE_TEXTURE, &m_activeTexture);
      glGetBooleanv(GL_COLOR_WRITEMASK, m_colorMask.data());
      for (std::size_t i = 0; i < kTests.size(); ++i) {
        m_enabled[i] = glIsEnabled(kTests[i]);
      }
      if (m_es3) {
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &m_readFramebuffer);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_vao);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &m_unpackBuffer);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        m_rasterDiscard = glIsEnabled(GL_RASTERIZER_DISCARD);
        glDisable(GL_RASTERIZER_DISCARD);
      }
      for (int i = 0; i < 2; ++i) {
        const GLint unit = i == 0 ? kClipMaskLowUnit : kClipMaskUnit;
        glActiveTexture(GL_TEXTURE0 + unit);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_textures[i]);
        if (m_es3) {
          glGetIntegerv(GL_SAMPLER_BINDING, &m_samplers[i]);
          glBindSampler(unit, 0);
        }
      }
      for (const auto test : kTests) {
        glDisable(test);
      }
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }

    ~ClipMaskState() {
      if (m_es3) {
        glBindVertexArray(static_cast<GLuint>(m_vao));
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(m_unpackBuffer));
        if (m_rasterDiscard) glEnable(GL_RASTERIZER_DISCARD);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(m_drawFramebuffer));
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(m_readFramebuffer));
      } else {
        if (m_attribute >= 0) {
          const auto index = static_cast<GLuint>(m_attribute);
          glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(m_attribBuffer));
          glVertexAttribPointer(index, m_size, static_cast<GLenum>(m_type), m_normalized != 0, m_stride, m_pointer);
          if (m_attribEnabled != 0) glEnableVertexAttribArray(index);
          else glDisableVertexAttribArray(index);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(m_drawFramebuffer));
      }
      glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(m_arrayBuffer));
      glUseProgram(static_cast<GLuint>(m_program));
      glViewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);
      for (int i = 0; i < 2; ++i) {
        const GLint unit = i == 0 ? kClipMaskLowUnit : kClipMaskUnit;
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(m_textures[i]));
        if (m_es3) glBindSampler(unit, static_cast<GLuint>(m_samplers[i]));
      }
      glActiveTexture(static_cast<GLenum>(m_activeTexture));
      glColorMask(m_colorMask[0], m_colorMask[1], m_colorMask[2], m_colorMask[3]);
      for (std::size_t i = 0; i < kTests.size(); ++i) {
        if (m_enabled[i]) glEnable(kTests[i]);
        else glDisable(kTests[i]);
      }
    }

    ClipMaskState(const ClipMaskState&) = delete;
    ClipMaskState& operator=(const ClipMaskState&) = delete;

    void saveAttribute(GLint attribute) {
      if (m_es3) return;
      m_attribute = attribute;
      const auto index = static_cast<GLuint>(attribute);
      glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &m_attribEnabled);
      glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &m_attribBuffer);
      glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_SIZE, &m_size);
      glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_TYPE, &m_type);
      glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &m_normalized);
      glGetVertexAttribiv(index, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &m_stride);
      glGetVertexAttribPointerv(index, GL_VERTEX_ATTRIB_ARRAY_POINTER, &m_pointer);
    }

  private:
    static constexpr std::array<GLenum, 8> kTests{
        GL_BLEND, GL_SCISSOR_TEST, GL_DITHER, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE,
        GL_SAMPLE_ALPHA_TO_COVERAGE, GL_SAMPLE_COVERAGE
    };
    const bool m_es3;
    GLboolean m_rasterDiscard = GL_FALSE;
    GLint m_program = 0, m_drawFramebuffer = 0, m_readFramebuffer = 0, m_arrayBuffer = 0;
    GLint m_vao = 0, m_unpackBuffer = 0, m_activeTexture = GL_TEXTURE0;
    std::array<GLint, 2> m_textures{}, m_samplers{};
    GLint m_attribute = -1, m_attribEnabled = 0, m_attribBuffer = 0, m_size = 4, m_type = GL_FLOAT;
    GLint m_normalized = 0, m_stride = 0;
    void* m_pointer = nullptr;
    std::array<GLint, 4> m_viewport{};
    std::array<GLboolean, 4> m_colorMask{};
    std::array<GLboolean, kTests.size()> m_enabled{};
  };
}

ShaderClipMask::~ShaderClipMask() { destroy(); }

void ShaderClipMask::releaseImages() {
  if (std::ranges::any_of(m_fbos, [](GLuint n) { return n != 0; })) {
    glDeleteFramebuffers(static_cast<GLsizei>(m_fbos.size()), m_fbos.data());
  }
  if (std::ranges::any_of(m_textures, [](GLuint n) { return n != 0; })) {
    glDeleteTextures(static_cast<GLsizei>(m_textures.size()), m_textures.data());
  }
  m_fbos = {};
  m_textures = {};
  m_tile = {};
  m_result = m_resultLow = 0;
  m_nibbles = false;
  m_width = 0;
  m_height = 0;
}

void ShaderClipMask::destroy() {
  releaseImages();
  m_program.destroy();
  if (m_vbo != 0) glDeleteBuffers(1, &m_vbo);
  if (m_vao != 0) glDeleteVertexArrays(1, &m_vao);
  m_vbo = 0;
  m_vao = 0;
  m_retryable = true;
}

void ShaderClipMask::abandon() noexcept {
  m_program.abandon();
  m_fbos = {};
  m_textures = {};
  m_tile = {};
  m_result = m_resultLow = 0;
  m_nibbles = false;
  m_width = 0;
  m_height = 0;
  m_vbo = 0;
  m_vao = 0;
  m_retryable = true;
}

bool ShaderClipMask::build(std::span<const ShaderClip> clips, const ShaderClipTile& tile, bool es3) {
  m_result = m_resultLow = 0;
  m_tile = {};
  m_error = {};
  m_retryable = true;
  const auto fail = [&](std::string_view reason) {
    m_error = reason;
    return false;
  };
  GLint maxSize = 0, samples = 0;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxSize);
  glGetIntegerv(GL_SAMPLES, &samples);
  if (clips.empty() || tile.x < 0 || tile.y < 0 || tile.x % 2 != 0 || tile.y % 2 != 0
      || tile.width <= 0 || tile.height <= 0 || tile.width > maxSize || tile.height > maxSize) {
    return fail("invalid clip-mask tile");
  }
  if (!clipMaskSupported() || !liveClipMaskCapabilities()) {
    m_retryable = false;
    return fail("deep clips need two spare texture units and supported fragment highp");
  }
  if (samples != 0) return fail("deep clip mask requires single-sample target coverage");
  // A replacement of an old private image must not restore its deleted name on the reserved unit.
  if (m_width != tile.width || m_height != tile.height) {
    releaseImages();
  }
  if (glGetError() != GL_NO_ERROR) return fail("GL error before clip-mask build");
  ClipMaskState state(es3);
  if (!m_program.isValid()) {
    try {
      m_program.create(kMaskVertex, maskFragment().c_str(), ShaderProgram::Clips::Ignore);
    } catch (const std::exception&) {
      m_retryable = false;
      return fail("clip-mask shader compile/link failure");
    }
  }
  if (m_width == 0) {
    const auto allocate = [&](bool nibbles) {
      const GLsizei count = nibbles ? 4 : 2;
      glGenTextures(count, m_textures.data());
      glGenFramebuffers(count, m_fbos.data());
      for (int i = 0; i < count; ++i) {
        if (m_textures[i] == 0 || m_fbos[i] == 0) return false;
        glBindTexture(GL_TEXTURE_2D, m_textures[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        const GLint internal = es3 ? (nibbles ? GL_RGBA4 : GL_RGBA8) : GL_RGBA;
        const GLenum type = nibbles ? GL_UNSIGNED_SHORT_4_4_4_4 : GL_UNSIGNED_BYTE;
        glTexImage2D(GL_TEXTURE_2D, 0, internal, tile.width, tile.height, 0, GL_RGBA, type, nullptr);
        glBindFramebuffer(GL_FRAMEBUFFER, m_fbos[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_textures[i], 0);
        const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        const GLenum error = glGetError();
        if (status != GL_FRAMEBUFFER_COMPLETE || error != GL_NO_ERROR) return false;
        for (const GLenum channel : {GL_RED_BITS, GL_GREEN_BITS, GL_BLUE_BITS, GL_ALPHA_BITS}) {
          GLint bits = 0;
          glGetIntegerv(channel, &bits);
          if (bits < (nibbles ? 4 : 8)) return false;
        }
      }
      return true;
    };
    if (!allocate(false)) {
      releaseImages();
      // RGBA8 renderability is not guaranteed by ES2. Two RGBA4 textures retain the same exact eight bytes of
      // ping-pong state per pixel, with high and low nibbles drawn separately. No alpha4/alpha8 approximation.
      if (!allocate(true)) {
        releaseImages();
        return fail("clip-mask RGBA8 and RGBA4 framebuffer allocation failed");
      }
      m_nibbles = true;
    }
    m_width = tile.width;
    m_height = tile.height;
  }
  const GLuint program = m_program.id();
  const GLint attr = glGetAttribLocation(program, "a_position");
  const auto uniform = [program](const char* name) { return glGetUniformLocation(program, name); };
  const GLint axesLoc = uniform("u_clip_axes"), boxesLoc = uniform("u_clip_boxes"), radiiLoc = uniform("u_clip_radii");
  const GLint countLoc = uniform("u_clip_count"), originLoc = uniform("u_mask_origin"), sizeLoc = uniform("u_mask_size");
  const GLint previousLoc = uniform("u_previous"), previousLowLoc = uniform("u_previous_low");
  const GLint hasPreviousLoc = uniform("u_has_previous"), nibblesLoc = uniform("u_nibbles");
  const GLint outLowLoc = uniform("u_output_low");
  if (attr < 0 || axesLoc < 0 || boxesLoc < 0 || radiiLoc < 0 || countLoc < 0 || originLoc < 0 || sizeLoc < 0
      || previousLoc < 0 || previousLowLoc < 0 || hasPreviousLoc < 0 || nibblesLoc < 0 || outLowLoc < 0) {
    return fail("clip-mask shader locations missing");
  }
  if (es3) {
    if (m_vao == 0) glGenVertexArrays(1, &m_vao);
    if (m_vao == 0) return fail("clip-mask VAO allocation failed");
    glBindVertexArray(m_vao);
  } else {
    state.saveAttribute(attr);
  }
  if (m_vbo == 0) {
    static constexpr std::array<GLfloat, 6> kTriangle{-1.0F, -1.0F, 3.0F, -1.0F, -1.0F, 3.0F};
    glGenBuffers(1, &m_vbo);
    if (m_vbo == 0) return fail("clip-mask VBO allocation failed");
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(kTriangle)), kTriangle.data(), GL_STATIC_DRAW);
    if (glGetError() != GL_NO_ERROR) {
      glDeleteBuffers(1, &m_vbo);
      m_vbo = 0;
      return fail("clip-mask triangle allocation failed");
    }
  } else {
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
  }
  glVertexAttribPointer(static_cast<GLuint>(attr), 2, GL_FLOAT, GL_FALSE, 0, nullptr);
  glEnableVertexAttribArray(static_cast<GLuint>(attr));
  glViewport(0, 0, tile.width, tile.height);
  glUseProgram(program);
  glUniform2f(originLoc, static_cast<float>(tile.x), static_cast<float>(tile.y));
  glUniform2f(sizeLoc, static_cast<float>(tile.width), static_cast<float>(tile.height));
  glUniform1i(previousLoc, kClipMaskUnit);
  glUniform1i(previousLowLoc, kClipMaskLowUnit);
  glUniform1i(nibblesLoc, m_nibbles ? 1 : 0);
  std::array<std::array<float, 4>, ShaderProgram::kMaxClips> axes, boxes, radii;
  std::size_t pass = 0;
  for (std::size_t i = 0; i < clips.size(); i += ShaderProgram::kMaxClips, ++pass) {
    const auto active = clips.subspan(i, std::min(ShaderProgram::kMaxClips, clips.size() - i));
    for (std::size_t j = 0; j < active.size(); ++j) {
      axes[j] = active[j].axes;
      boxes[j] = active[j].box;
      radii[j] = active[j].radii;
    }
    const auto count = static_cast<GLsizei>(active.size());
    glUniform1i(countLoc, count);
    glUniform4fv(axesLoc, count, axes[0].data());
    glUniform4fv(boxesLoc, count, boxes[0].data());
    glUniform4fv(radiiLoc, count, radii[0].data());
    const auto output = pass % 2;
    glActiveTexture(GL_TEXTURE0 + kClipMaskUnit);
    glBindTexture(GL_TEXTURE_2D, m_textures[1 - output]);
    if (m_nibbles) {
      glActiveTexture(GL_TEXTURE0 + kClipMaskLowUnit);
      glBindTexture(GL_TEXTURE_2D, m_textures[3 - output]);
    }
    glUniform1i(hasPreviousLoc, pass != 0 ? 1 : 0);
    glBindFramebuffer(GL_FRAMEBUFFER, m_fbos[output]);
    glUniform1i(outLowLoc, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (m_nibbles) {
      glBindFramebuffer(GL_FRAMEBUFFER, m_fbos[2 + output]);
      glUniform1i(outLowLoc, 1);
      glDrawArrays(GL_TRIANGLES, 0, 3);
    }
  }
  glDisableVertexAttribArray(static_cast<GLuint>(attr));
  if (glGetError() != GL_NO_ERROR) return fail("clip-mask draw failed");
  const auto output = (pass - 1) % 2;
  m_result = m_textures[output];
  m_resultLow = m_nibbles ? m_textures[output + 2] : 0;
  m_tile = tile;
  return true;
}
