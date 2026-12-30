// Model test for parked textures: random leases, parks, returns and coverage changes while the picture's file is
// rewritten or deleted at any point. Invariants: a texture that comes back shows the picture that was parked, whatever
// became of the file; once things settle every active lease that had a texture has one, and a texture whose leases are
// all parked is gone; onChange never runs from inside a call. Then saved pixels that cannot be read, or not in time: the
// file stands in for them only while it is still the one that was shown.
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/sys/sys.h"
#include "core/timer_manager.h"
#include "render/core/shared_texture_cache.h"
#include "render/gl_shared_context.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <GLES3/gl3.h>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <poll.h>
#include <print>
#include <random>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
  namespace fs = std::filesystem;

  constexpr unsigned kSeeds = 100;
  constexpr int kSteps = 60;
  constexpr std::array<TextureCoverage, 2> kCoverages{TextureCoverage{}, TextureCoverage{.width = 16, .height = 8}};

  struct Consumer {
    SharedTextureCache::Lease lease;
    bool parked = false;
    bool hadTexture = false;
    std::optional<std::uint32_t> shown; // the colour of the picture it got
    int width = 0;                      // of its texture
    // The width of a reduction asked for since. That one is decoded from the file as it is then.
    std::optional<int> asked;
  };

  std::uint32_t colourOf(TextureId texture) {
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, static_cast<GLuint>(texture.value()), 0);
    std::array<std::uint8_t, 4> px{};
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    return (std::uint32_t{px[0]} << 16U) | (std::uint32_t{px[1]} << 8U) | px[2];
  }

  struct Run {
    SharedTextureCache& cache;
    fs::path file;
    std::mt19937 rng;
    unsigned seed;
    std::array<Consumer, 3> consumers;
    bool insideCall = false;
    std::uint32_t nextColour = 1;
    std::string trace; // printed with a failure

    void write(bool replace) {
      nextColour = (nextColour * 2654435761U) >> 8U;
      const std::string svg = std::format(
          R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32"><rect width="64" height="32" fill="#{:06x}"/></svg>)",
          nextColour & 0xFFFFFFU
      );
      const fs::path target = replace ? fs::path(file.string() + ".new") : file;
      std::ofstream(target, std::ios::trunc) << svg;
      if (replace) {
        fs::rename(target, file);
      }
    }

    template <typename Call> void call(Call&& body) {
      insideCall = true;
      body();
      insideCall = false;
    }

    // Runs what the main loop has waiting; waits for more up to `ms`.
    void pump(int ms) {
      std::vector<pollfd> fds{{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0}};
      cache.addPollFds(fds);
      if (poll(fds.data(), static_cast<nfds_t>(fds.size()), ms) > 0) {
        if ((fds[0].revents & POLLIN) != 0) {
          DeferredCall::drainWakeFd();
          for (auto& fn : DeferredCall::takePending()) {
            fn();
          }
        }
        cache.dispatch(fds, 1);
      }
      for (Consumer& consumer : consumers) {
        look(consumer);
      }
    }

    void look(Consumer& consumer) {
      const TextureHandle texture = consumer.lease.texture();
      if (!texture.valid()) {
        return;
      }
      const std::uint32_t colour = colourOf(texture.id);
      if (std::exchange(consumer.width, texture.width) != texture.width || consumer.asked == texture.width) {
        consumer.shown.reset();
        consumer.asked.reset();
      }
      if (consumer.shown && *consumer.shown != colour) {
        std::println(stderr, "seed {}: lease {} showed {:06x} and now shows {:06x}{}", seed, &consumer - consumers.data(),
                     *consumer.shown, colour, trace);
        TEST_CHECK(false);
      }
      if (consumer.shown != colour) {
        trace += std::format("\n  lease {} shows {:06x} at {}", &consumer - consumers.data(), colour, texture.width);
      }
      consumer.shown = colour;
      consumer.hadTexture = true;
    }

    [[nodiscard]] bool settled() const {
      bool active = false;
      for (const Consumer& consumer : consumers) {
        active = active || (!consumer.lease.empty() && !consumer.parked);
      }
      for (const Consumer& consumer : consumers) {
        if (consumer.lease.empty()) {
          continue;
        }
        const bool valid = consumer.lease.texture().valid();
        if (!consumer.parked && !valid && (consumer.hadTexture || !consumer.lease.failed())) {
          return false;
        }
        if (!active && consumer.parked && valid) {
          return false;
        }
      }
      return true;
    }

    void settle(const char* when) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (!settled()) {
        if (std::chrono::steady_clock::now() > deadline) {
          std::println(stderr, "seed {}: does not settle {}{}", seed, when, trace);
          for (const Consumer& c : consumers) {
            std::println(stderr, "  lease={} parked={} had={} valid={} failed={}", !c.lease.empty(), c.parked, c.hadTexture,
                         c.lease.texture().valid(), c.lease.failed());
          }
          TEST_CHECK(false);
        }
        pump(20);
      }
    }

    void step() {
      const std::size_t which = rng() % consumers.size();
      Consumer& consumer = consumers[which];
      const auto log = [&](std::string_view what) { trace += std::format("\n  {} {}", what, which); };
      switch (rng() % 9) {
      case 0:
      case 1:
        if (consumer.lease.empty()) {
          log("acquire");
          call([&] {
            consumer.lease = cache.acquire(
                {.path = file.string(), .coverage = kCoverages[rng() % 2]}, nullptr, [this] { TEST_CHECK(!insideCall); },
                SharedTextureCache::Parking::Allowed
            );
          });
          look(consumer);
        }
        break;
      case 2:
        if (rng() % 3 == 0) {
          log("release");
          call([&] { consumer = {}; });
        }
        break;
      case 3:
      case 4:
        if (consumer.hadTexture) { // the wallpaper parks only what it shows
          log("park");
          call([&] { consumer.lease.park(); });
          consumer.parked = true;
        }
        break;
      case 5:
        if (consumer.parked) {
          log("unpark");
          call([&] { consumer.lease.unpark(); });
          consumer.parked = false;
          look(consumer);
        }
        break;
      case 6:
        write(rng() % 2 == 0);
        trace += std::format("\n  file is {:06x}", nextColour & 0xFFFFFFU);
        break;
      case 7:
        if (rng() % 2 == 0) {
          fs::remove(file);
        } else if (!consumer.lease.empty()) {
          const std::size_t coverage = rng() % 2;
          log(coverage == 0 ? "whole" : "reduced");
          consumer.asked = coverage == 0 ? 64 : 16;
          call([&] { consumer.lease.setCoverage(kCoverages[coverage]); });
        }
        break;
      default:
        pump(static_cast<int>(rng() % 4));
        break;
      }
    }

    void run() {
      write(false);
      for (int i = 0; i < kSteps; ++i) {
        step();
        if (rng() % 12 == 0) {
          settle("on the way");
        }
      }
      settle("at the end");
      // Everything parked, the file gone: all of it comes back.
      for (Consumer& consumer : consumers) {
        if (consumer.hadTexture) {
          call([&] { consumer.lease.park(); });
          consumer.parked = true;
        } else {
          call([&] { consumer = {}; });
        }
      }
      settle("parked");
      fs::remove(file);
      for (Consumer& consumer : consumers) {
        if (consumer.parked) {
          call([&] { consumer.lease.unpark(); });
          consumer.parked = false;
        }
      }
      settle("back without the file");
      call([&] { consumers = {}; });
    }
  };

  // Cuts every saved copy of this process to nothing, so that reading one fails.
  void spoilSavedPixels() {
    int spoiled = 0;
    for (const auto& link : fs::directory_iterator("/proc/self/fd")) {
      std::error_code ec;
      if (fs::read_symlink(link.path(), ec).string().contains("/parked.")) {
        TEST_CHECK(::ftruncate(std::stoi(link.path().filename().string()), 0) == 0);
        ++spoiled;
      }
    }
    TEST_CHECK(spoiled > 0);
  }

  enum class Trouble { Unreadable, Stalled };

  void checkTrouble(SharedTextureCache& cache, const fs::path& file, Trouble trouble, bool replaced) {
    Run run{.cache = cache, .file = file, .rng = {}, .seed = 0};
    run.write(false);
    SharedTextureCache::Lease& lease = run.consumers[0].lease;
    lease = cache.acquire({.path = file.string()}, nullptr, [] {}, SharedTextureCache::Parking::Allowed);
    run.settle("before the trouble");
    const std::uint32_t first = colourOf(lease.texture().id);
    lease.park();
    run.consumers[0].parked = true;
    run.settle("parked before the trouble");
    if (replaced) {
      run.write(true);
    }

    std::promise<void> hold;
    const std::shared_future<void> held = hold.get_future().share();
    if (trouble == Trouble::Unreadable) {
      spoilSavedPixels();
    } else {
      for (std::size_t i = 0; i < BlockingPool::kMaxThreads; ++i) {
        BlockingPool::instance().run([held] { held.wait(); });
      }
    }
    run.consumers[0].parked = false;
    lease.unpark();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!lease.texture().valid() && !lease.failed() && std::chrono::steady_clock::now() < deadline) {
      TimerManager::instance().tick();
      run.pump(20);
    }
    TEST_CHECK(lease.texture().valid() == !replaced);
    TEST_CHECK(lease.failed() == replaced);
    if (!replaced) {
      TEST_CHECK(colourOf(lease.texture().id) == first);
    }
    hold.set_value();
    if (replaced && trouble == Trouble::Stalled) {
      // The disk is back: so is the picture that was shown, not the one in the file now.
      lease.park();
      lease.unpark();
      run.settle("after the stall");
      TEST_CHECK(colourOf(lease.texture().id) == first);
    }
    lease.reset();
  }
} // namespace

TEST_MAIN(texture_parking) {
  const unsigned seeds = argc > 1 ? static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)) : kSeeds;
  const fs::path dir = fs::path("/var/tmp") / std::format("texture-parking-test-{}", ::getpid());
  fs::create_directories(dir);
  if (sys::inMemoryFilesystem(dir)) {
    std::println("skip: /var/tmp is in memory");
    fs::remove_all(dir);
    return 77;
  }
  setenv("XDG_CACHE_HOME", dir.c_str(), 1);
  GlSharedContext shared;
  shared.initializeSurfaceless();
  TEST_CHECK(shared.makeCurrentSurfaceless());
  {
    SharedTextureCache cache;
    cache.initialize(&shared);
    for (unsigned seed = 0; seed < seeds; ++seed) {
      auto run = std::make_unique<Run>(cache, dir / "picture.svg", std::mt19937(seed), seed);
      run->run();
    }
    for (const Trouble trouble : {Trouble::Unreadable, Trouble::Stalled}) {
      checkTrouble(cache, dir / "trouble.svg", trouble, false);
      checkTrouble(cache, dir / "trouble.svg", trouble, true);
    }
  }
  std::size_t left = 0;
  for (const auto& entry : fs::directory_iterator(dir / "andromeda" / "textures")) {
    left += entry.path().filename().string().starts_with("parked.") ? 1U : 0U;
  }
  TEST_CHECK(left == 0);
  shared.cleanup();
  fs::remove_all(dir);
  return 0;
}
