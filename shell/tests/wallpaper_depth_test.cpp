#include "core/deferred_call.h"
#include "render/core/image_encoder.h"
#include "render/core/image_file_loader.h"
#include "wallpaper/wallpaper_depth.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <poll.h>
#include <print>
#include <random>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

  namespace fs = std::filesystem;
  using State = WallpaperDepth::State;

  // Each version of a test wallpaper is one flat gray, so a mask tells which picture it was made from.
  int shade(int wallpaper, int version) { return wallpaper * 60 + version % 60; }

  void runPending() {
    for (auto& call : DeferredCall::takePending()) {
      call();
    }
  }

  // Waits for a worker to finish, then runs what it posted; false when none does in time.
  bool awaitWorker(int timeoutMs = 10000) {
    pollfd wake{.fd = DeferredCall::wakeFd(), .events = POLLIN, .revents = 0};
    if (::poll(&wake, 1, timeoutMs) <= 0) {
      return false;
    }
    DeferredCall::drainWakeFd();
    runPending();
    return true;
  }

  enum class Reply { Mask, BadExit, WrongSize, TimedOut };

  struct Helper {
    struct Call {
      std::vector<std::string> args;
      process::RunCallbacks callbacks;
      process::RunOptions options;
    };

    std::optional<Call> running;
    std::set<int> failed; // shades the helper has failed on
    int starts = 0;
    bool refuse = false;
    bool allowed = true;
    bool wanted = false;

    WallpaperDepth::StartHelper function() {
      return [this](const auto& args, process::RunCallbacks callbacks, process::RunOptions options) {
        TEST_CHECK(!running); // never two helpers at once
        TEST_CHECK(wanted);
        TEST_CHECK(allowed);
        TEST_CHECK(args.size() == 2 && args[0] == "helper" && args[1] == "model");
        TEST_CHECK(options.timeout == std::chrono::seconds(30));
        TEST_CHECK(options.stdinData && options.stdinData->starts_with("ADP1"));
        TEST_CHECK(!failed.contains(pixel(*options.stdinData))); // no retry after a failure
        ++starts;
        if (refuse) {
          failed.insert(pixel(*options.stdinData));
          return false;
        }
        running = Call{args, std::move(callbacks), std::move(options)};
        return true;
      };
    }

    static int pixel(const std::string& input) { return static_cast<unsigned char>(input[12]); }

    static std::size_t side(const std::string& input, std::size_t at) {
      std::size_t value = 0;
      for (std::size_t i = 0; i < 4; ++i) {
        value |= static_cast<std::size_t>(static_cast<unsigned char>(input[at + i])) << (8 * i);
      }
      return value;
    }

    void finish(Reply reply = Reply::Mask) {
      TEST_CHECK(running.has_value());
      Call call = std::move(*running);
      running.reset();
      const std::string& input = *call.options.stdinData;
      const std::size_t pixels = side(input, 4) * side(input, 8);
      TEST_CHECK(input.size() == 12 + pixels * 3);
      const bool cancelled = call.options.cancel->load();
      process::RunResult result{.exitCode = 0, .out = {}, .err = {}};
      if (cancelled || reply == Reply::TimedOut) {
        result.exitCode = -1;
        result.timedOut = true;
      } else if (reply == Reply::BadExit) {
        result.exitCode = 1;
      }
      if (!cancelled && reply != Reply::Mask) {
        failed.insert(pixel(input));
      }
      const std::string mask(reply == Reply::WrongSize ? pixels - 1 : pixels, static_cast<char>(pixel(input)));
      call.callbacks.stdOut(std::string_view(mask).substr(0, mask.size() / 2));
      call.callbacks.stdOut(std::string_view(mask).substr(mask.size() / 2));
      call.callbacks.onExit(std::move(result));
    }
  };

  struct Wallpaper {
    std::string path;
    int width = 64;
    int height = 48;
    int version = 0;
  };

  struct Fixture {
    fs::path root;
    fs::path cache;
    std::vector<Wallpaper> wallpapers;
    Helper helper;
    std::unique_ptr<WallpaperDepth> depth;

    Fixture() {
      std::string pattern = (fs::temp_directory_path() / "wallpaper-depth-test-XXXXXX").string();
      TEST_CHECK(::mkdtemp(pattern.data()) != nullptr);
      root = pattern;
      cache = root / "cache";
      for (int i = 0; i < 3; ++i) {
        wallpapers.push_back({.path = (root / ("w" + std::to_string(i) + ".png")).string()});
        write(i);
      }
      // Longer than the decode limit, so the mask is resized back to the wallpaper's own size.
      wallpapers[2].width = 2400;
      wallpapers[2].height = 64;
      write(2);
      create();
    }

    ~Fixture() {
      depth.reset();
      while (awaitWorker(200)) {
      }
      fs::remove_all(root);
    }

    void create() {
      depth = std::make_unique<WallpaperDepth>("helper", "model", cache, helper.function(), [this] {
        return helper.allowed;
      });
      helper.wanted = false;
    }

    void write(int i) {
      Wallpaper& wallpaper = wallpapers[static_cast<std::size_t>(i)];
      ++wallpaper.version;
      std::vector<std::uint8_t> rgba(
          static_cast<std::size_t>(wallpaper.width) * static_cast<std::size_t>(wallpaper.height) * 4,
          static_cast<std::uint8_t>(shade(i, wallpaper.version))
      );
      for (std::size_t at = 3; at < rgba.size(); at += 4) {
        rgba[at] = 255;
      }
      const auto png = encodePng(rgba.data(), wallpaper.width, wallpaper.height);
      // Put in place whole and dated: a worker that looks in between would see one picture as two versions.
      const std::string next = wallpaper.path + ".next";
      std::ofstream(next, std::ios::binary | std::ios::trunc)
          .write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
      fs::last_write_time(next, fs::file_time_type{} + std::chrono::seconds(wallpaper.version));
      fs::rename(next, wallpaper.path);
    }

    void want(bool wanted) {
      helper.wanted = wanted;
      depth->setWanted(wanted);
    }

    void show(const std::vector<int>& indices) {
      std::vector<std::string> paths;
      for (const int i : indices) {
        paths.push_back(wallpapers[static_cast<std::size_t>(i)].path);
      }
      depth->setWallpapers(std::move(paths));
    }

    void allow(bool allowed) {
      helper.allowed = allowed;
      depth->allowedChanged();
    }

    // A mask given out was made from the wallpaper asked for, at that wallpaper's size.
    void checkMasks(bool current) {
      for (std::size_t i = 0; i < wallpapers.size(); ++i) {
        const auto mask = depth->maskPath(wallpapers[i].path);
        if (!mask) {
          continue;
        }
        const auto image = loadImageFile(*mask);
        TEST_CHECK(image.has_value());
        TEST_CHECK(image->width == wallpapers[i].width && image->height == wallpapers[i].height);
        const int value = image->rgba[0];
        TEST_CHECK(value / 60 == static_cast<int>(i));
        if (current) {
          TEST_CHECK(value == shade(static_cast<int>(i), wallpapers[i].version));
        }
        // Beside it: the picture the helper saw, at most its input size, the mask in alpha.
        const auto picture = loadImageFile(WallpaperDepth::pictureFileFor(*mask).string());
        TEST_CHECK(picture.has_value());
        TEST_CHECK(picture->width == std::min(wallpapers[i].width, 1920));
        TEST_CHECK(picture->rgba[0] == value && picture->rgba[3] == value);
      }
    }

    // With work wanted and allowed, every shown wallpaper reaches Ready or Failed.
    void settle(const std::vector<int>& shown) {
      for (;;) {
        runPending();
        const bool done = std::ranges::all_of(shown, [this](int i) {
          const auto state = depth->state(wallpapers[static_cast<std::size_t>(i)].path);
          return state == State::Ready || state == State::Failed;
        });
        if (done) {
          return;
        }
        if (helper.running) {
          helper.finish();
        } else {
          TEST_CHECK(awaitWorker()); // no state without an exit
        }
      }
    }

    void awaitHelper() {
      while (!helper.running) {
        TEST_CHECK(awaitWorker());
      }
    }

    std::optional<State> state(int i) const { return depth->state(wallpapers[static_cast<std::size_t>(i)].path); }
    std::optional<std::string> mask(int i) const {
      return depth->maskPath(wallpapers[static_cast<std::size_t>(i)].path);
    }

    std::size_t cachedMasks() const {
      std::size_t count = 0;
      std::error_code ec;
      for (const auto& file : fs::directory_iterator(cache, ec)) {
        const std::string name = file.path().filename().string();
        count += name.starts_with("wallpaper-depth-") && !name.ends_with(".picture.png") ? 1U : 0U;
      }
      return count;
    }
  };

  void checkUnwantedDoesNothing() {
    Fixture f;
    f.show({0, 1});
    f.depth->allowedChanged();
    TEST_CHECK(!awaitWorker(200));
    TEST_CHECK(f.helper.starts == 0 && !f.state(0) && !f.mask(0) && !fs::exists(f.cache));
  }

  void checkMakeAndReuse() {
    Fixture f;
    int changes = 0;
    auto connection = f.depth->changed().connect([&changes] { ++changes; });
    f.want(true);
    f.show({0, 2, 0});
    f.settle({0, 2});
    TEST_CHECK(f.helper.starts == 2 && changes == 2 && f.cachedMasks() == 2);
    f.checkMasks(true);

    f.depth.reset();
    f.create();
    f.want(true);
    f.allow(false);
    f.show({0, 1});
    while (f.state(0) != State::Ready || f.state(1) != State::Waiting) {
      TEST_CHECK(awaitWorker());
    }
    TEST_CHECK(f.helper.starts == 2); // the cache needs no permission, a new mask does
    f.allow(true);
    f.settle({0, 1});
    TEST_CHECK(f.helper.starts == 3);
  }

  void checkFailureIsFinal() {
    for (const Reply reply : {Reply::BadExit, Reply::WrongSize, Reply::TimedOut}) {
      Fixture f;
      f.want(true);
      f.show({0});
      f.awaitHelper();
      f.helper.finish(reply);
      TEST_CHECK(f.state(0) == State::Failed && !f.mask(0));
      f.show({1});
      f.settle({1});
      f.show({0});
      f.settle({0});
      f.want(false);
      f.want(true);
      f.settle({0});
      TEST_CHECK(f.helper.starts == 2 && f.state(0) == State::Failed);
      f.write(0);
      f.show({0});
      f.settle({0});
      TEST_CHECK(f.helper.starts == 3 && f.state(0) == State::Ready);
    }
    Fixture f;
    f.helper.refuse = true;
    f.want(true);
    f.show({0});
    f.settle({0});
    f.show({0});
    f.settle({0});
    TEST_CHECK(f.helper.starts == 1 && f.state(0) == State::Failed);
  }

  void checkNoWorkForOtherFiles() {
    Fixture f;
    const auto missing = (f.root / "missing.png").string();
    const auto animated = (f.root / "moving.gif").string();
    // Two 1x1 frames.
    const std::string frame("\x2c\0\0\0\0\x01\0\x01\0\0\x02\x02\x44\x01\0", 15);
    const std::string gif = std::string("GIF89a\x01\0\x01\0\x80\0\0\0\0\0\xff\xff\xff", 19) + frame + frame + ";";
    std::ofstream(animated, std::ios::binary) << gif;
    f.want(true);
    f.depth->setWallpapers({"color:#102030", (f.root / "clip.mp4").string(), missing, animated});
    TEST_CHECK(!f.depth->state("color:#102030") && !f.depth->state((f.root / "clip.mp4").string()));
    while (f.depth->state(missing) != State::Failed || f.depth->state(animated) != State::Failed) {
      TEST_CHECK(awaitWorker());
    }
    TEST_CHECK(f.helper.starts == 0 && f.cachedMasks() == 0);
  }

  void checkLateAndStaleResults() {
    Fixture f;
    int changes = 0;
    auto connection = f.depth->changed().connect([&changes] { ++changes; });
    f.want(true);
    f.show({0});
    f.awaitHelper();
    f.show({});
    f.helper.finish();
    TEST_CHECK(awaitWorker()); // the write
    TEST_CHECK(f.cachedMasks() == 1 && changes == 0 && !f.mask(0));
    f.show({0});
    f.settle({0});
    TEST_CHECK(f.helper.starts == 1 && f.mask(0));

    f.show({1});
    f.awaitHelper();
    f.write(1);
    f.helper.finish();
    f.settle({1});
    TEST_CHECK(f.helper.starts == 3 && f.cachedMasks() == 2);
    f.checkMasks(true);
  }

  void checkCacheKeepsTheRecentlyUsed() {
    Fixture f;
    fs::create_directories(f.cache);
    std::ofstream(f.cache / "wallpaper-depth-notes.png") << "not ours";
    std::ofstream(f.cache / "other.png") << "not ours";
    f.want(true);
    std::vector<std::string> made;
    for (std::size_t i = 0; i < WallpaperDepth::kCachedMasks + 3; ++i) {
      f.write(0);
      f.show({0});
      f.settle({0});
      made.push_back(*f.mask(0));
    }
    TEST_CHECK(f.cachedMasks() == WallpaperDepth::kCachedMasks + 1); // and the planted look-alike
    TEST_CHECK(!fs::exists(made[2]) && fs::exists(made[3]) && fs::exists(made.back()));
    // A picture goes with its mask.
    TEST_CHECK(!fs::exists(WallpaperDepth::pictureFileFor(made[2])));
    TEST_CHECK(fs::exists(WallpaperDepth::pictureFileFor(made[3])));
    TEST_CHECK(fs::exists(f.cache / "wallpaper-depth-notes.png") && fs::exists(f.cache / "other.png"));
  }

  void checkDestroyedWhileRunning() {
    Fixture f;
    f.want(true);
    f.show({0});
    f.depth.reset(); // with a worker busy
    while (awaitWorker(200)) {
    }
    f.create();
    f.want(true);
    f.show({0});
    f.awaitHelper();
    const auto cancel = f.helper.running->options.cancel;
    f.depth.reset();
    TEST_CHECK(cancel->load());
    f.helper.finish();
    TEST_CHECK(!awaitWorker(200) && f.cachedMasks() == 0);
  }

  // A picture that takes the place of the old one while a worker reads it: a failure on it counts for the new version,
  // so the helper never sees it twice. The delay sweeps over the time a worker needs.
  void checkReplacedWhileRead() {
    Fixture f;
    f.want(true);
    for (int round = 0; round < 200; ++round) {
      f.helper.failed.clear(); // the shades come round again
      f.write(0);
      f.show({0});
      TEST_CHECK(awaitWorker()); // the lookup; its answer starts the read
      const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(2 * round);
      while (std::chrono::steady_clock::now() < until) {
      }
      f.write(0);
      f.awaitHelper();
      f.helper.finish(Reply::BadExit);
      f.show({0});
      f.settle({0});
    }
  }

  void checkRandomSequences() {
    for (unsigned seed = 1; seed <= 60; ++seed) {
      std::mt19937 random(seed);
      const auto pick = [&random](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
      Fixture f;
      std::vector<int> shown;
      for (int step = 0; step < 80; ++step) {
        switch (pick(12)) {
        case 0:
          f.want(pick(4) != 0);
          break;
        case 1: {
          shown.clear();
          for (int i = 0; i < 3; ++i) {
            if (pick(2) == 0) {
              shown.push_back(i);
            }
          }
          std::ranges::shuffle(shown, random);
          f.show(shown);
          break;
        }
        case 2:
          f.write(pick(3));
          if (pick(2) == 0) {
            f.show(shown);
          }
          break;
        case 3:
          f.allow(pick(3) != 0);
          break;
        case 4:
        case 5:
          if (f.helper.running) {
            f.helper.finish(pick(5) == 0 ? static_cast<Reply>(1 + pick(3)) : Reply::Mask);
          }
          break;
        case 6:
          if (pick(8) == 0) {
            const bool wanted = f.helper.wanted;
            f.depth.reset();
            f.create();
            f.helper.failed.clear();
            if (f.helper.running) {
              f.helper.finish();
            }
            f.want(wanted);
            f.show(shown);
          }
          break;
        default:
          (void)awaitWorker(pick(2) == 0 ? 0 : 5);
          break;
        }
        f.checkMasks(false);
      }
      f.want(true);
      f.allow(true);
      f.show(shown);
      f.settle(shown);
      // One more look, for a file that changed after its last answer.
      f.show(shown);
      f.settle(shown);
      f.checkMasks(true);
      for (const int i : shown) {
        TEST_CHECK(f.mask(i).has_value() == (f.state(i) == State::Ready));
      }
    }
  }

} // namespace

TEST_MAIN(wallpaper_depth) {
  checkUnwantedDoesNothing();
  checkMakeAndReuse();
  checkFailureIsFinal();
  checkNoWorkForOtherFiles();
  checkLateAndStaleResults();
  checkCacheKeepsTheRecentlyUsed();
  checkDestroyedWhileRunning();
  checkReplacedWhileRead();
  checkRandomSequences();
  std::println("wallpaper_depth: ok");
  return 0;
}
