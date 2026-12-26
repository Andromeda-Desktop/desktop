#include "render/core/shared_texture_cache.h"
#include "render/gl_shared_context.h"

#include <GLES2/gl2.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {
void require(bool value, const char* message) {
  if (!value) { throw std::runtime_error(message); }
}
struct TempDir {
  std::filesystem::path path;
  TempDir() {
    char name[] = "/tmp/andromeda-file-generation-XXXXXX";
    const char* made = mkdtemp(name);
    require(made != nullptr, "mkdtemp");
    path = made;
  }
  ~TempDir() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};
using Pixel = std::array<unsigned char, 4>;
constexpr Pixel red{255, 0, 0, 255}, blue{0, 0, 255, 255}, green{0, 255, 0, 255};

void bmp(const std::filesystem::path& path, const Pixel& color) {
  constexpr std::size_t w = 64, h = 64, offset = 54, bytes = w * h * 3;
  std::vector<unsigned char> data(offset + bytes, 0);
  const auto write32 = [&](std::size_t i, std::uint32_t value) {
    for (unsigned shift = 0; shift < 4; ++shift) {
      data[i + shift] = static_cast<unsigned char>(value >> (shift * 8));
    }
  };
  data[0] = 'B'; data[1] = 'M';
  write32(2, static_cast<std::uint32_t>(data.size()));
  write32(10, offset); write32(14, 40); write32(18, w); write32(22, h);
  data[26] = 1; data[28] = 24;
  write32(34, bytes);
  for (std::size_t i = offset; i < data.size(); i += 3) {
    data[i] = color[2]; data[i + 1] = color[1]; data[i + 2] = color[0];
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  require(bool(out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()))), "write BMP");
}

void await(SharedTextureCache& cache, const SharedTextureCache::Lease& lease) {
  const auto end = std::chrono::steady_clock::now() + 4s;
  while (!lease.texture().valid() && !lease.failed() && std::chrono::steady_clock::now() < end) {
    std::vector<pollfd> fds;
    const auto start = cache.addPollFds(fds);
    require(start < fds.size(), "wake fd");
    const int count = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 50);
    require(count >= 0, "poll");
    if (count > 0) { cache.dispatch(fds, start); }
  }
  require(lease.texture().valid() || lease.failed(), "lease completed");
}

void pixel(GlSharedContext& gl, const SharedTextureCache::Lease& lease, int side, const Pixel& expected) {
  require(gl.makeCurrentSurfaceless(), "bind root");
  const auto texture = lease.texture();
  require(texture.valid() && texture.width == side && texture.height == side, "valid expected size");
  GLuint fbo = 0;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture.id.value(), 0);
  require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "readback FBO");
  Pixel got{};
  glReadPixels(side / 2, side / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
  require(got == expected, "pixel data matches requested generation");
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
}

bool cachedFile(const std::filesystem::path& cache) {
  std::error_code ec;
  for (const auto& file : std::filesystem::directory_iterator(cache / "andromeda" / "textures", ec)) {
    if (file.path().extension() == ".rgba") { return true; }
  }
  return false;
}
} // namespace

int main() {
  try {
    TempDir dir;
    const auto cacheDir = dir.path / "cache";
    require(setenv("XDG_CACHE_HOME", cacheDir.c_str(), 1) == 0, "isolated image disk cache");
    const auto path = dir.path / "wallpaper.bmp";
    bmp(path, red);
    const auto a = imageFileGeneration(path.string());
    require(a.has_value(), "generation A");
    const auto oldMtime = std::filesystem::last_write_time(path);
    const auto loadedA = loadVerifiedImageFile(path.string(), *a);
    require(loadedA && loadedA->width == 64 && loadedA->rgba[0] == 255 && loadedA->rgba[2] == 0, "verified decoder A");
    GlSharedContext gl;
    gl.initializeSurfaceless();
    require(gl.makeCurrentSurfaceless(), "initial GL");
    std::cout << "GENERATION_RENDERER " << reinterpret_cast<const char*>(glGetString(GL_RENDERER)) << '\n';
    SharedTextureCache cache;
    cache.initialize(&gl);
    const TextureCoverage reduced{.width = 32, .height = 32, .centerCrop = true};
    const SharedTextureRequest legacy{.path=path.string()};
    const SharedTextureRequest ar{.path=path.string(), .coverage=reduced, .generation=a};
    const SharedTextureRequest af{.path=path.string(), .generation=a};
    auto oldLegacy = cache.acquire(legacy, nullptr, {});
    auto oldA = cache.acquire(af, nullptr, {});
    auto oldReduced = cache.acquire(ar, nullptr, {});
    await(cache, oldLegacy); await(cache, oldA); await(cache, oldReduced);
    pixel(gl, oldLegacy, 64, red); pixel(gl, oldA, 64, red); pixel(gl, oldReduced, 32, red);
    require(!oldLegacy.sourceGeneration() && oldA.sourceGeneration() == a && oldReduced.sourceGeneration() == a, "generation attached only to verified ready lease");
    const auto diskEnd = std::chrono::steady_clock::now() + 3s;
    while (!cachedFile(cacheDir) && std::chrono::steady_clock::now() < diskEnd) { std::this_thread::sleep_for(10ms); }
    require(cachedFile(cacheDir), "verified reduced disk cache written");
    oldReduced.reset();
    std::this_thread::sleep_for(2ms);
    bmp(path, blue);
    std::filesystem::last_write_time(path, oldMtime);
    const auto b = imageFileGeneration(path.string());
    require(b && b != a && b->inode == a->inode && b->size == a->size && b->mtimeNs == a->mtimeNs, "same inode size and mtime rewrite has distinct generation");
    require(!loadVerifiedImageFile(path.string(), *a), "old expected generation cannot decode new bytes");
    auto legacyAgain = cache.acquire(legacy, nullptr, {});
    pixel(gl, legacyAgain, 64, red);
    auto newB = cache.acquire({.path=path.string(), .generation=b}, nullptr, {});
    auto newReducedB = cache.acquire({.path=path.string(), .coverage=reduced, .generation=b}, nullptr, {});
    // A's reduced pixels are recovered from a verified key even though the current path is now B.
    auto restoredA = cache.acquire(ar, nullptr, {});
    // This A coverage was never stored; it must fail rather than use B's bytes.
    auto staleA = cache.acquire({.path=path.string(), .coverage={.width=16,.height=16,.centerCrop=true}, .generation=a}, nullptr, {});
    await(cache, newB); await(cache, newReducedB); await(cache, restoredA); await(cache, staleA);
    pixel(gl, oldA, 64, red); pixel(gl, newB, 64, blue); pixel(gl, newReducedB, 32, blue); pixel(gl, restoredA, 32, red);
    require(newB.sourceGeneration() == b && restoredA.sourceGeneration() == a, "texture identity follows bytes");
    require(staleA.failed() && !staleA.sourceGeneration() && !staleA.texture().valid(), "uncached old generation fails rather than aliases");
    const auto other = dir.path / "replacement.bmp";
    bmp(other, green);
    std::filesystem::rename(other, path);
    const auto replacement = imageFileGeneration(path.string());
    require(replacement && replacement != b, "rename-over changes generation");
    auto newC = cache.acquire({.path=path.string(), .generation=replacement}, nullptr, {});
    await(cache, newC);
    pixel(gl, newC, 64, green); pixel(gl, newB, 64, blue);
    require(newC.sourceGeneration() == replacement, "rename-over identity");
    std::cout << "GENERATION_SAME_PATH_INODE_SIZE_MTIME_PASS DISK_PASS LEGACY_UNCHANGED STALE_REJECT PASS RENAME_PASS\n";
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "proof: %s\n", e.what());
    return 1;
  }
}
