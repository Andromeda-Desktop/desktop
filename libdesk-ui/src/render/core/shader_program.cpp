#include "render/core/shader_program.h"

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
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

  constexpr std::string_view kClipGlsl = R"(
uniform int u_clip_count;
uniform vec4 u_clip_axes[3];
uniform vec4 u_clip_boxes[3];
uniform vec4 u_clip_radii[3];

float clip_coverage(vec4 axes, vec4 box, vec4 radii) {
    vec2 half_size = box.zw * 0.5;
    vec2 centered = axes.xy * gl_FragCoord.x + axes.zw * gl_FragCoord.y + box.xy - half_size;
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
    }
    unclipped_main();
    gl_FragColor *= coverage;
}
)";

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
    src += kClipGlsl;
    return src;
  }

  // The clips of setClips(), one array per uniform.
  std::array<std::array<float, 4>, ShaderProgram::kMaxClips> g_clipAxes;
  std::array<std::array<float, 4>, ShaderProgram::kMaxClips> g_clipBoxes;
  std::array<std::array<float, 4>, ShaderProgram::kMaxClips> g_clipRadii;
  GLsizei g_clipCount = 0;
  std::uint64_t g_clipRevision = 0; // 0 without clips, else unique to one setClips()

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
  struct PreloadGroup {
    std::string appId;
    std::unordered_map<std::string, GLuint> programs;
    std::vector<std::string> used;
  };
  struct PreloadContext {
    EGLDisplay display;
    EGLContext context;
    std::shared_ptr<PreloadGroup> group;
  };
  // Registration ties GL names to a share-group lifetime, not a reusable EGL handle.
  std::mutex g_contextMutex;
  std::vector<PreloadContext> g_contexts;

  auto findContext(EGLDisplay display, EGLContext context) {
    return std::ranges::find_if(g_contexts, [&](const auto& c) {
      return c.display == display && c.context == context;
    });
  }

  std::shared_ptr<PreloadGroup> currentPreloadGroup() {
    const EGLDisplay display = eglGetCurrentDisplay();
    const EGLContext context = eglGetCurrentContext();
    const std::lock_guard lock(g_contextMutex);
    const auto it = findContext(display, context);
    return it == g_contexts.end() ? nullptr : it->group;
  }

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

  // File layout: the GLenum binary format, then the driver's blob.
  bool loadBinary(GLuint program, const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<char> data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    GLenum format = 0;
    if (data.size() <= sizeof(format)) {
      return false;
    }
    std::memcpy(&format, data.data(), sizeof(format));
    glProgramBinary(program, format, data.data() + sizeof(format), static_cast<GLsizei>(data.size() - sizeof(format)));
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked == GL_FALSE) {
      while (glGetError() != GL_NO_ERROR) {
      }
    }
    return linked == GL_TRUE;
  }

  void saveBinary(GLuint program, const std::filesystem::path& path) {
    GLint length = 0;
    glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &length);
    if (length <= 0) {
      return;
    }
    GLenum format = 0;
    std::vector<char> data(sizeof(format) + static_cast<std::size_t>(length));
    GLsizei written = 0;
    glGetProgramBinary(program, length, &written, &format, data.data() + sizeof(format));
    if (written <= 0) {
      return;
    }
    std::memcpy(data.data(), &format, sizeof(format));
    andromeda::writeFileAsync(path, std::string(data.data(), sizeof(format) + static_cast<std::size_t>(written)));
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
  if (!m_takesClips || m_clips.revision == g_clipRevision) {
    return;
  }
  if (!m_clips.located) {
    m_clips = {
        .located = true,
        .count = glGetUniformLocation(m_program, "u_clip_count"),
        .axes = glGetUniformLocation(m_program, "u_clip_axes"),
        .boxes = glGetUniformLocation(m_program, "u_clip_boxes"),
        .radii = glGetUniformLocation(m_program, "u_clip_radii")
    };
  }
  m_clips.revision = g_clipRevision;
  glUniform1i(m_clips.count, g_clipCount);
  if (g_clipCount > 0) {
    glUniform4fv(m_clips.axes, g_clipCount, g_clipAxes[0].data());
    glUniform4fv(m_clips.boxes, g_clipCount, g_clipBoxes[0].data());
    glUniform4fv(m_clips.radii, g_clipCount, g_clipRadii[0].data());
  }
}

bool ShaderProgram::hasClips() noexcept { return g_clipCount > 0; }

void ShaderProgram::setClips(std::span<const ShaderClip> clips) {
  static std::uint64_t last = 0;
  const std::size_t count = std::min(clips.size(), kMaxClips);
  for (std::size_t i = 0; i < count; ++i) {
    g_clipAxes[i] = clips[i].axes;
    g_clipBoxes[i] = clips[i].box;
    g_clipRadii[i] = clips[i].radii;
  }
  g_clipCount = static_cast<GLsizei>(count);
  g_clipRevision = count == 0 ? 0 : ++last;
}

void ShaderProgram::create(const char* vertexSource, const char* source, Clips clips) {
  destroy();
  m_takesClips = clips == Clips::Cut;
  const std::string clipped = m_takesClips ? clippedFragment(source) : std::string{};
  const char* const fragmentSource = m_takesClips ? clipped.c_str() : source;
  const auto buildStart = std::chrono::steady_clock::now();
  const auto group = currentPreloadGroup();
  const std::lock_guard lock(g_preloadMutex);
  const std::optional<BinaryCache>& cache = binaryCache();
  std::filesystem::path cached;
  if (cache.has_value()) {
    cached = binaryPath(*cache, vertexSource, fragmentSource);
    std::string name = cached.filename().string();
    if (group) {
      if (const auto it = group->programs.find(name); it != group->programs.end()) {
        m_program = it->second;
        group->programs.erase(it);
        if (!group->appId.empty()) {
          group->used.push_back(std::move(name));
        }
        startup_metrics::recordProgramPreloaded();
        return;
      }
      if (!group->appId.empty()) {
        group->used.push_back(std::move(name));
      }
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
    saveBinary(m_program, cached);
  }
  startup_metrics::recordProgramBuild(
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - buildStart).count()
  );
}

void ShaderProgram::registerPreloadContext(EGLDisplay display, EGLContext context, EGLContext share) {
  if (display == EGL_NO_DISPLAY || context == EGL_NO_CONTEXT) {
    return;
  }
  const std::lock_guard lock(g_contextMutex);
  const auto existing = findContext(display, context);
  if (existing != g_contexts.end()) {
    g_contexts.erase(existing);
  }
  std::shared_ptr<PreloadGroup> group;
  if (share != EGL_NO_CONTEXT) {
    const auto parent = findContext(display, share);
    if (parent == g_contexts.end()) {
      return;
    }
    group = parent->group;
  } else {
    group = std::make_shared<PreloadGroup>();
  }
  g_contexts.push_back({display, context, std::move(group)});
}

void ShaderProgram::unregisterPreloadContext(EGLDisplay display, EGLContext context, bool retireGroup) {
  const std::lock_guard lock(g_contextMutex);
  const auto it = findContext(display, context);
  if (it == g_contexts.end()) {
    return;
  }
  if (retireGroup) {
    const auto group = it->group;
    std::erase_if(g_contexts, [&](const auto& c) { return c.group == group; });
  } else {
    g_contexts.erase(it);
  }
}

void ShaderProgram::preloadCached(const std::string& appId, const std::function<void()>& started) {
  const auto group = currentPreloadGroup();
  const std::lock_guard lock(g_preloadMutex);
  started();
  if (!group) {
    return;
  }
  const std::optional<BinaryCache>& cache = binaryCache();
  if (!cache.has_value()) {
    return;
  }
  group->appId = appId;
  std::ifstream list(preloadListPath(cache->dir, appId));
  for (std::string name; std::getline(list, name);) {
    if (name.empty() || name.find('/') != std::string::npos || group->programs.contains(name)) {
      continue;
    }
    const GLuint program = glCreateProgram();
    if (program != 0 && loadBinary(program, cache->dir / name)) {
      group->programs.emplace(std::move(name), program);
    } else if (program != 0) {
      glDeleteProgram(program);
    }
  }
  // Another context of the share group uses these programs next.
  glFlush();
}

std::vector<GLuint> shaderProofPendingPrograms() {
  const auto group = currentPreloadGroup();
  const std::lock_guard lock(g_preloadMutex);
  std::vector<GLuint> ids;
  if (group) {
    for (const auto& [name, id] : group->programs) {
      ids.push_back(id);
    }
  }
  return ids;
}

void ShaderProgram::saveUsedForPreload() {
  const auto group = currentPreloadGroup();
  const std::lock_guard lock(g_preloadMutex);
  // Checked before binaryCache(): its first call needs a current context, which a process that never preloads may
  // not have here.
  if (!group || group->appId.empty() || !binaryCache().has_value()) {
    return;
  }
  const std::filesystem::path path = preloadListPath(binaryCache()->dir, group->appId);
  std::string content;
  for (const std::string& name : group->used) {
    content += name + '\n';
  }
  group->appId.clear();
  group->used.clear();
  // The current EGL context belongs to this live share group, so unused programs can be deleted here.
  for (const auto& [name, program] : group->programs) {
    glDeleteProgram(program);
  }
  group->programs.clear();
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
