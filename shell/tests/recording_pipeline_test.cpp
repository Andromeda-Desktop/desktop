// Records drawn pictures and tones with the real pipeline and a software encoder, then reads the files back with
// ffprobe and ffmpeg: pauses, sound switches, a still screen, a crash and a full disk. Every case runs in a process of
// its own, all at once. Without the encoder or ffprobe the test is skipped.
#include "system/gstreamer_api.h"
#include "capture/recording_pipeline.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <numbers>
#include <poll.h>
#include <print>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <sys/wait.h>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <vector>

using namespace recording;
using namespace std::chrono_literals;

namespace {

  constexpr int kSkipped = 77;

  int g_failures = 0;
  std::string g_case;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      std::println(stderr, "FAIL {}: {}", g_case, what);
    }
  }

  Time now() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return std::chrono::seconds(ts.tv_sec) + std::chrono::nanoseconds(ts.tv_nsec);
  }

  std::string output(const std::string& command) {
    std::string out;
    FILE* pipe = popen(command.c_str(), "r");
    std::array<char, 65536> buffer{};
    while (const std::size_t n = fread(buffer.data(), 1, buffer.size(), pipe)) {
      out.append(buffer.data(), n);
    }
    pclose(pipe);
    return out;
  }

  // A moving picture; `rate` pictures a second.
  RecordingPipeline::Setup setup(const std::string& file, const char* rate) {
    return {
        .id = 1,
        .file = file,
        .source =
            [rate](const RecordingPipeline::Make& make) {
              GstElement* src = make("videotestsrc");
              GstElement* filter = make("capsfilter");
              gstreamer().gst_util_set_object_arg(G_OBJECT(src), "pattern", "ball");
              g_object_set(src, "is-live", TRUE, nullptr);
              gstreamer().gst_util_set_object_arg(
                  G_OBJECT(filter), "caps", std::format("video/x-raw,width=320,height=180,framerate={}", rate).c_str()
              );
              return std::vector<GstElement*>{src, filter};
            },
        .crop = {},
        .testParts = true,
    };
  }

  // Waits up to `most` for an event of type E, and gives what came before it to nobody.
  template <class E> std::optional<E> waitFor(RecordingPipeline& pipeline, Time most) {
    const Time end = now() + most;
    while (now() < end) {
      pollfd fd{.fd = pipeline.pollFd(), .events = POLLIN, .revents = 0};
      poll(&fd, 1, 20);
      for (const Event& event : pipeline.dispatch()) {
        if (const E* e = std::get_if<E>(&event)) {
          return *e;
        }
      }
    }
    return std::nullopt;
  }
  void run(RecordingPipeline& pipeline, Time until) {
    while (now() < until) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - now()).count();
      pollfd fd{.fd = pipeline.pollFd(), .events = POLLIN, .revents = 0};
      poll(&fd, 1, static_cast<int>(std::clamp<long>(left, 1, 20)));
      for (const Event& event : pipeline.dispatch()) {
        const auto* lost = std::get_if<SoundLost>(&event);
        check(lost == nullptr, lost != nullptr ? "a sound was lost: " + lost->reason : "");
        const auto* broke = std::get_if<PipelineBroke>(&event);
        check(broke == nullptr, broke != nullptr ? "it broke: " + broke->reason : "");
      }
    }
  }

  Time begin(RecordingPipeline& pipeline) {
    const std::string error = pipeline.start();
    check(error.empty(), "it starts: " + error);
    const auto started = waitFor<Started>(pipeline, 5s);
    check(started.has_value(), "the first picture comes");
    return started.has_value() ? started->at : now();
  }
  void end(RecordingPipeline& pipeline, Time at) {
    pipeline.endFile(at);
    check(waitFor<FileEnded>(pipeline, 5s).has_value(), "the file ends");
  }

  std::vector<double> numbers(const std::string& text) {
    std::istringstream in(text);
    std::vector<double> out;
    std::string line;
    while (std::getline(in, line)) {
      if (!line.empty() && (std::isdigit(static_cast<unsigned char>(line[0])) != 0 || line[0] == '-')) {
        out.push_back(std::atof(line.c_str()));
      }
    }
    return out;
  }
  // When each picture is shown, in seconds.
  std::vector<double> pictures(const std::string& file) {
    auto times =
        numbers(output("ffprobe -v error -select_streams v -show_entries packet=pts_time -of csv=p=0 '" + file + "'"));
    std::ranges::sort(times);
    return times;
  }
  double lengthOf(const std::string& file, const char* stream) {
    const auto n = numbers(output(
        std::format("ffprobe -v error -select_streams {} -show_entries stream=duration -of csv=p=0 '{}'", stream, file)
    ));
    return n.empty() ? -1.0 : n.front();
  }
  std::string errors(const std::string& file) {
    return output("ffmpeg -v error -i '" + file + "' -fps_mode passthrough -enc_time_base:v 1/90000 -f null - 2>&1");
  }

  // The sound as mono samples, 48000 a second.
  std::vector<float> samples(const std::string& file) {
    const std::string raw = output("ffmpeg -v error -i '" + file + "' -map 0:a -ac 1 -ar 48000 -f f32le - 2>/dev/null");
    std::vector<float> out(raw.size() / sizeof(float));
    std::memcpy(out.data(), raw.data(), out.size() * sizeof(float));
    return out;
  }
  // How loud `frequency` is between two times.
  double tone(const std::vector<float>& sound, double from, double to, double frequency) {
    const auto first = static_cast<std::size_t>(from * 48000.0);
    const auto last = std::min(static_cast<std::size_t>(to * 48000.0), sound.size());
    double re = 0.0;
    double im = 0.0;
    for (std::size_t i = first; i < last; ++i) {
      const double angle = 2.0 * std::numbers::pi * frequency * static_cast<double>(i) / 48000.0;
      re += sound[i] * std::cos(angle);
      im += sound[i] * std::sin(angle);
    }
    return last > first ? 2.0 * std::hypot(re, im) / static_cast<double>(last - first) : 0.0;
  }

  void close(double value, double wanted, double most, const std::string& what) {
    check(std::abs(value - wanted) <= most, std::format("{}: {:.3f}, not {:.3f}", what, value, wanted));
  }

  double msSince(Time from) { return std::chrono::duration<double, std::milli>(now() - from).count(); }

  template <class Fn> double timedMs(const std::string& label, Fn&& fn, double maxMs = 50.0) {
    const Time t0 = now();
    fn();
    const double ms = msSince(t0);
    std::println("  time {}: {:.2f} ms", label, ms);
    check(ms <= maxMs, std::format("{} took {:.2f} ms (limit {:.0f} ms)", label, ms, maxMs));
    return ms;
  }

  // start() makes the whole pipeline. This counts its own work and not the wait for a processor on a busy machine; that
  // it does not wait for a source shows in the cases where one hangs.
  std::string startWithinLimit(RecordingPipeline& pipeline, const std::string& label, double* most = nullptr) {
    constexpr double kMaxWorkMs = 20.0;
    const auto worked = [] {
      timespec time{};
      clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time);
      return static_cast<double>(time.tv_sec) * 1e3 + static_cast<double>(time.tv_nsec) / 1e6;
    };
    const double before = worked();
    std::string error = pipeline.start();
    const double ms = worked() - before;
    std::println("  work {}: {:.2f} ms", label, ms);
    check(ms <= kMaxWorkMs, std::format("{} worked {:.2f} ms (limit {:.0f} ms)", label, ms, kMaxWorkMs));
    if (most != nullptr) {
      *most = std::max(*most, ms);
    }
    return error;
  }

  // ---- gate element ----------------------------------------------------------------------------------------------

  struct GateState {
    explicit GateState(bool hold) : block(hold) {}

    bool block = false;
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false;
    bool released = false;
    bool fail = false;
    bool emitError = false;
    GstElement* element = nullptr;

    bool isEntered() {
      const std::scoped_lock lock(mutex);
      return entered;
    }

    bool waitEntered(Time most = 5s) {
      std::unique_lock lock(mutex);
      return cv.wait_for(lock, most, [this] { return entered; });
    }

    void release(bool shouldFail = false, bool withError = false) {
      {
        const std::scoped_lock lock(mutex);
        fail = shouldFail;
        emitError = withError;
        released = true;
      }
      cv.notify_all();
    }

    void postErrorNow(const char* message) {
      GstElement* target = nullptr;
      {
        const std::scoped_lock lock(mutex);
        if (element != nullptr) {
          target = static_cast<GstElement*>(gstreamer().gst_object_ref(element));
        }
      }
      if (target == nullptr) {
        return;
      }
      GError* err = g_error_new_literal(g_quark_from_static_string("test-gate"), 1, message);
      gstreamer().gst_element_post_message(target, gstreamer().gst_message_new_error(GST_OBJECT_CAST(target), err, ""));
      g_error_free(err);
      gstreamer().gst_object_unref(target);
    }
  };

  struct GateBin {
    GstBin parent;
  };
  struct GateBinClass {
    GstBinClass parentClass;
  };

  GObjectClass* g_gateParentObjectClass = nullptr;
  GstElementClass* g_gateParentElementClass = nullptr;

  GQuark gateQuark() {
    static const GQuark q = g_quark_from_static_string("andromeda-test-gate-state");
    return q;
  }

  std::shared_ptr<GateState> gateStateOf(GstElement* element) {
    auto* ptr = static_cast<std::shared_ptr<GateState>*>(g_object_get_qdata(G_OBJECT(element), gateQuark()));
    return ptr != nullptr ? *ptr : nullptr;
  }

  void gateDispose(GObject* object) {
    if (auto state = gateStateOf(GST_ELEMENT_CAST(object))) {
      const std::scoped_lock lock(state->mutex);
      if (state->element == GST_ELEMENT_CAST(object)) {
        state->element = nullptr;
      }
    }
    g_gateParentObjectClass->dispose(object);
  }

  GstStateChangeReturn gateChangeState(GstElement* element, GstStateChange transition) {
    if (transition == GST_STATE_CHANGE_READY_TO_PAUSED) {
      if (auto state = gateStateOf(element)) {
        bool shouldFail = false;
        bool shouldError = false;
        {
          std::unique_lock lock(state->mutex);
          state->entered = true;
          state->cv.notify_all();
          if (state->block) {
            state->cv.wait(lock, [&] { return state->released; });
          }
          shouldFail = state->fail;
          shouldError = state->emitError;
        }
        if (shouldError) {
          GError* err = g_error_new_literal(g_quark_from_static_string("test-gate"), 1, "test gate failed");
          gstreamer().gst_element_post_message(
              element, gstreamer().gst_message_new_error(GST_OBJECT_CAST(element), err, "")
          );
          g_error_free(err);
        }
        if (shouldFail) {
          return GST_STATE_CHANGE_FAILURE;
        }
      }
    }
    return g_gateParentElementClass->change_state(element, transition);
  }

  void gateClassInit(gpointer klass, gpointer /*data*/) {
    auto* objectClass = G_OBJECT_CLASS(klass);
    // The checking macros call into a library the tests load on first use only.
    auto* elementClass = static_cast<GstElementClass*>(klass);
    g_gateParentObjectClass = G_OBJECT_CLASS(g_type_class_peek_parent(klass));
    g_gateParentElementClass = static_cast<GstElementClass*>(g_type_class_peek_parent(klass));
    objectClass->dispose = gateDispose;
    elementClass->change_state = gateChangeState;
    gstreamer().gst_element_class_set_static_metadata(
        elementClass, "Test Gate", "Generic/Bin", "Blocks READY_TO_PAUSED until released", "test"
    );
  }

  GType gateBinType() {
    static const GType type = [] {
      const GTypeInfo info{
          .class_size = sizeof(GateBinClass),
          .base_init = nullptr,
          .base_finalize = nullptr,
          .class_init = gateClassInit,
          .class_finalize = nullptr,
          .class_data = nullptr,
          .instance_size = sizeof(GateBin),
          .n_preallocs = 0,
          .instance_init = nullptr,
          .value_table = nullptr,
      };
      return g_type_register_static(gstreamer().gst_bin_get_type(), "AndromedaTestGateBin", &info, GTypeFlags(0));
    }();
    return type;
  }

  void attachGate(GstElement* gate, GstElement* inner, const std::shared_ptr<GateState>& state) {
    {
      const std::scoped_lock lock(state->mutex);
      state->element = gate;
    }
    g_object_set_qdata_full(
        G_OBJECT(gate), gateQuark(), new std::shared_ptr<GateState>(state),
        [](gpointer p) { delete static_cast<std::shared_ptr<GateState>*>(p); }
    );
    gstreamer().gst_bin_add(GST_BIN_CAST(gate), inner);
    GstPad* innerSrc = gstreamer().gst_element_get_static_pad(inner, "src");
    GstPad* ghost = gstreamer().gst_ghost_pad_new("src", innerSrc);
    gstreamer().gst_object_unref(innerSrc);
    gstreamer().gst_element_add_pad(gate, ghost);
  }

  GstElement* makeAudioGate(bool isMicrophone, const std::shared_ptr<GateState>& state) {
    GstElement* gate = GST_ELEMENT_CAST(g_object_new(gateBinType(), nullptr));
    GstElement* src = gstreamer().gst_element_factory_make("audiotestsrc", nullptr);
    g_object_set(src, "is-live", TRUE, "freq", isMicrophone ? 3000.0 : 440.0, "volume", 0.3, nullptr);
    attachGate(gate, src, state);
    return gate;
  }

  void registerGateFactory() {
    gstreamer().gst_element_register(nullptr, "testgate", GST_RANK_NONE, gateBinType());
  }

  // ---- cases -----------------------------------------------------------------------------------------------------

  void sounds(const std::string& file) {
    RecordingPipeline pipeline(setup(file, "30/1"));
    const Time start = begin(pipeline);
    pipeline.setSound({.microphone = false, .computer = true});
    run(pipeline, start + 1500ms);
    pipeline.setSound({.microphone = true, .computer = true});
    run(pipeline, start + 3s);
    pipeline.setSound({.microphone = true, .computer = false});
    run(pipeline, start + 4500ms);
    pipeline.setSound({});
    run(pipeline, start + 6s);
    end(pipeline, start + 6s);
    close(lengthOf(file, "v"), 6.0, 0.05, "the length of the pictures");
    close(lengthOf(file, "a"), 6.0, 0.1, "the length of the sound");
    check(errors(file).empty(), "it plays without an error: " + errors(file));
    const auto sound = samples(file);
    // Away from the switches: a source takes a moment to open.
    for (const auto& [from, to, computer, microphone] :
         {std::tuple{0.5, 1.4, true, false},
          {2.0, 2.9, true, true},
          {3.3, 4.4, false, true},
          {4.8, 5.8, false, false}}) {
      const double low = tone(sound, from, to, 440.0);
      const double high = tone(sound, from, to, 3000.0);
      check(
          (low > 0.1) == computer && (computer || low < 0.01),
          std::format("the computer's sound at {} s: {:.3f}", from, low)
      );
      check(
          (high > 0.1) == microphone && (microphone || high < 0.01),
          std::format("the microphone at {} s: {:.3f}", from, high)
      );
    }
  }

  void pauses(const std::string& file) {
    RecordingPipeline pipeline(setup(file, "30/1"));
    const Time start = begin(pipeline);
    pipeline.setSound({.microphone = false, .computer = true});
    run(pipeline, start + 1500ms);
    pipeline.pause(now());
    const Time paused = now();
    run(pipeline, paused + 2s);
    const Time resumed = now();
    pipeline.resume(resumed);
    run(pipeline, resumed + 1s);
    pipeline.pause(resumed + 1s);
    run(pipeline, resumed + 1500ms);
    pipeline.resume(resumed + 1500ms);
    run(pipeline, resumed + 2500ms);
    end(pipeline, resumed + 2500ms);
    const double wanted = std::chrono::duration<double>(paused - start).count() + 2.0;
    close(lengthOf(file, "v"), wanted, 0.05, "the pictures without the pauses");
    close(lengthOf(file, "a"), wanted, 0.1, "the sound without the pauses");
    const auto times = pictures(file);
    double gap = 0.0;
    for (std::size_t i = 1; i < times.size(); ++i) {
      gap = std::max(gap, times[i] - times[i - 1]);
    }
    check(gap < 0.075, std::format("no gap between pictures, the longest is {:.3f} s", gap));
    // A tone that is cut and joined stays there all the time.
    const auto sound = samples(file);
    for (double at = 0.5; at + 0.1 < wanted - 0.1; at += 0.05) {
      check(tone(sound, at, at + 0.05, 440.0) > 0.03, std::format("the tone goes on at {:.2f} s", at));
    }
  }

  // Two seconds between pictures, as on a screen where nothing moves.
  void still(const std::string& file) {
    RecordingPipeline pipeline(setup(file, "1/2"));
    const Time start = begin(pipeline);
    run(pipeline, start + 1s);
    pipeline.pause(start + 1s);
    run(pipeline, start + 3s); // the picture at 2 s falls in the pause
    pipeline.resume(start + 3s);
    run(pipeline, start + 5s);
    end(pipeline, start + 5s);
    close(lengthOf(file, "v"), 3.0, 0.05, "the full length, though nothing moved");
    const auto times = pictures(file);
    check(
        std::ranges::any_of(times, [](double t) { return std::abs(t - 1.0) < 0.03; }),
        "what changed in the pause shows from the resume on"
    );
    check(times.size() >= 4 && times.front() < 0.001, std::format("{} pictures", times.size()));
  }

  // The file is read as it was at the moment of a crash.
  void crashAt(const std::string& file, const char* rate) {
    const pid_t child = fork();
    if (child == 0) {
      RecordingPipeline pipeline(setup(file, rate));
      const Time start = begin(pipeline);
      pipeline.setSound({.microphone = false, .computer = true});
      run(pipeline, start + 6s);
      _exit(1);
    }
    std::this_thread::sleep_for(5500ms);
    kill(child, SIGKILL);
    waitpid(child, nullptr, 0);
    const auto times = pictures(file);
    check(
        !times.empty() && times.back() > 2.5, std::format("it plays up to {:.1f} s", times.empty() ? 0.0 : times.back())
    );
    check(tone(samples(file), 0.5, 2.0, 440.0) > 0.1, "with its sound");
  }

  void crash(const std::string& file) { crashAt(file, "30/1"); }
  // Many packets of sound follow each other, which the muxer writes down in another way.
  void crashStill(const std::string& file) { crashAt(file, "5/1"); }

  void fullDisk(const std::string& file) {
    signal(SIGXFSZ, SIG_IGN);
    RecordingPipeline pipeline(setup(file, "30/1"));
    const Time start = begin(pipeline);
    run(pipeline, start + 4s);
    // No byte more from now on.
    const rlimit limit{.rlim_cur = std::filesystem::file_size(file), .rlim_max = RLIM_INFINITY};
    setrlimit(RLIMIT_FSIZE, &limit);
    const auto broke = waitFor<PipelineBroke>(pipeline, 5s);
    check(broke.has_value(), "it says that it cannot write");
    check(broke.has_value() && broke->plays && !broke->reason.empty(), "and that there is a file");
    const auto times = pictures(file);
    check(
        !times.empty() && times.back() > 2.0, std::format("it plays up to {:.1f} s", times.empty() ? 0.0 : times.back())
    );
  }

  // Ended before anything came, and torn down at any moment.
  void early(const std::string& file) {
    for (const Time after : {0ms, 5ms, 50ms, 300ms}) {
      RecordingPipeline pipeline(setup(file, "30/1"));
      check(pipeline.start().empty(), "it starts");
      pipeline.setSound({.microphone = true, .computer = true});
      std::this_thread::sleep_for(after);
      pipeline.setSound({});
      pipeline.setSound({.microphone = true, .computer = false});
    }
    RecordingPipeline pipeline(setup(file, "30/1"));
    const Time start = begin(pipeline);
    for (int i = 0; i < 40; ++i) {
      pipeline.setSound({.microphone = i % 2 == 0, .computer = i % 3 == 0});
      i % 5 == 0 ? pipeline.pause(now()) : pipeline.resume(now());
      run(pipeline, now() + 15ms);
    }
    pipeline.setSound({});
    run(pipeline, start + 1s);
    end(pipeline, now());
    check(errors(file).empty(), "it plays after many switches: " + errors(file));
  }

  // The screen is unplugged: with the end of its pictures, or with an error.
  void gone(const std::string& file) {
    for (const bool withError : {false, true}) {
      RecordingPipeline::Setup s = setup(file, "30/1");
      s.source = [withError, usual = s.source](const RecordingPipeline::Make& make) {
        auto elements = usual(make);
        if (withError) {
          elements.push_back(make("identity"));
          g_object_set(elements.back(), "error-after", 45, nullptr);
        } else {
          g_object_set(elements.front(), "num-buffers", 45, nullptr);
        }
        return elements;
      };
      RecordingPipeline pipeline(std::move(s));
      const Time start = begin(pipeline);
      const auto ended = waitFor<SourceGone>(pipeline, 5s);
      check(ended.has_value(), "it says that the pictures ended");
      close(std::chrono::duration<double>(now() - start).count(), 1.5, 0.2, "at once");
      end(pipeline, ended.has_value() ? ended->at : now());
      close(lengthOf(file, "v"), 1.5, 0.15, "the length");
      check(errors(file).empty(), "it plays: " + errors(file));
    }
  }

  // The screen changes its size, and its shape.
  void resized(const std::string& file) {
    GstElement* filter = nullptr;
    RecordingPipeline::Setup s = setup(file, "30/1");
    s.source = [&filter, usual = s.source](const RecordingPipeline::Make& make) {
      auto elements = usual(make);
      filter = elements.back();
      return elements;
    };
    RecordingPipeline pipeline(std::move(s));
    const Time start = begin(pipeline);
    run(pipeline, start + 1s);
    gstreamer().gst_util_set_object_arg(G_OBJECT(filter), "caps", "video/x-raw,width=180,height=320,framerate=30/1");
    run(pipeline, start + 2s);
    end(pipeline, start + 2s);
    const std::string size =
        output("ffprobe -v error -select_streams v -show_entries stream=width,height -of csv=p=0 '" + file + "'");
    check(size == "320,180\n", "the size stays: " + size);
    close(lengthOf(file, "v"), 2.0, 0.05, "the length");
    check(errors(file).empty(), "it plays: " + errors(file));
    const std::string sizes =
        output("ffmpeg -v error -ss 1.7 -i '" + file + "' -frames:v 1 -vf 'crop=60:180:0:0,format=gray' -f rawvideo -");
    check(
        !sizes.empty() && std::ranges::all_of(sizes, [](char c) { return static_cast<unsigned char>(c) < 24; }),
        "borders beside a tall picture"
    );
  }

  void crop(const std::string& file) {
    RecordingPipeline::Setup s = setup(file, "30/1");
    s.crop = CropGeometry{
        .stream = {.x = 0, .y = 0, .width = 160, .height = 90}, .region = {.x = 10, .y = 20, .width = 101, .height = 50}
    };
    RecordingPipeline pipeline(std::move(s));
    const Time start = begin(pipeline);
    run(pipeline, start + 500ms);
    end(pipeline, start + 500ms);
    const std::string size =
        output("ffprobe -v error -select_streams v -show_entries stream=width,height -of csv=p=0 '" + file + "'");
    check(size == "202,100\n", "an area at twice the pixels: " + size);
  }

  void hangingSound(const std::string& file) {
    auto micGate = std::make_shared<GateState>(true);
    auto compGate = std::make_shared<GateState>(false);
    RecordingPipeline::Setup s = setup(file, "30/1");
    s.soundSource = [micGate, compGate](bool isMicrophone) {
      return makeAudioGate(isMicrophone, isMicrophone ? micGate : compGate);
    };
    RecordingPipeline pipeline(std::move(s));
    const Time start = begin(pipeline);
    timedMs("hanging sound setSound", [&] { pipeline.setSound({.microphone = true, .computer = true}); });
    check(micGate->waitEntered(), "microphone gate entered READY->PAUSED");
    run(pipeline, start + 1500ms);
    const Time endStart = now();
    timedMs("hanging sound endFile", [&] { pipeline.endFile(start + 1500ms); });
    const auto ended = waitFor<FileEnded>(pipeline, 5s);
    const double endWaitMs = msSince(endStart);
    std::println("  time hanging sound FileEnded: {:.2f} ms", endWaitMs);
    check(ended.has_value(), "the file ends while microphone hangs");
    close(lengthOf(file, "v"), 1.5, 0.1, "the length of the pictures");
    close(lengthOf(file, "a"), 1.5, 0.15, "the length of the sound");
    check(errors(file).empty(), "it plays without an error: " + errors(file));
    const auto sound = samples(file);
    check(tone(sound, 0.5, 1.3, 440.0) > 0.1, "the computer tone went on");
    check(tone(sound, 0.5, 1.3, 3000.0) < 0.01, "the hanging microphone stayed silent");
    micGate->release(true, true);
    auto done = pipeline.drop();
    check(done.wait_for(5s) == std::future_status::ready, "drop completes after release");
  }

  void switchWhileHanging(const std::string& file) {
    for (const bool failOld : {false, true}) {
      auto gate1 = std::make_shared<GateState>(true);
      auto gate2 = std::make_shared<GateState>(false);
      std::atomic<int> micCalls = 0;
      RecordingPipeline::Setup s = setup(file, "30/1");
      s.soundSource = [gate1, gate2, &micCalls](bool isMicrophone) {
        if (!isMicrophone) {
          return makeAudioGate(false, gate2);
        }
        return makeAudioGate(true, micCalls++ == 0 ? gate1 : gate2);
      };
      RecordingPipeline pipeline(std::move(s));
      const Time start = begin(pipeline);
      timedMs("switch setSound(on) hanging", [&] { pipeline.setSound({.microphone = true, .computer = false}); });
      check(gate1->waitEntered(), "first microphone gate entered");
      timedMs("switch setSound(off) while hanging", [&] { pipeline.setSound({}); });
      timedMs("switch setSound(on) new bin", [&] { pipeline.setSound({.microphone = true, .computer = false}); });
      run(pipeline, start + 1s);
      gate1->release(failOld, failOld);
      run(pipeline, start + 1800ms);
      timedMs("switch endFile", [&] { pipeline.endFile(start + 1800ms); });
      check(waitFor<FileEnded>(pipeline, 5s).has_value(), "the file ends after switch");
      check(errors(file).empty(), "it plays without an error: " + errors(file));
      const auto sound = samples(file);
      check(tone(sound, 0.6, 1.5, 3000.0) > 0.1, "the replacement microphone tone plays");
      check(pipeline.drop().wait_for(5s) == std::future_status::ready, "drop completes");
    }
  }

  void releaseAfterEnd(const std::string& file) {
    auto micGate = std::make_shared<GateState>(true);
    auto compGate = std::make_shared<GateState>(true);
    RecordingPipeline::Setup s = setup(file, "30/1");
    s.soundSource = [micGate, compGate](bool isMicrophone) {
      return makeAudioGate(isMicrophone, isMicrophone ? micGate : compGate);
    };
    RecordingPipeline pipeline(std::move(s));
    const Time start = begin(pipeline);
    timedMs("releaseAfterEnd setSound", [&] { pipeline.setSound({.microphone = true, .computer = true}); });
    check(micGate->waitEntered() && compGate->waitEntered(), "both gates entered");
    timedMs("releaseAfterEnd switch mic off", [&] { pipeline.setSound({.microphone = false, .computer = true}); });
    run(pipeline, start + 400ms);
    timedMs("releaseAfterEnd endFile", [&] { pipeline.endFile(start + 400ms); });
    check(waitFor<FileEnded>(pipeline, 5s).has_value(), "file ends while both gates still hang");
    micGate->release(false, false);
    compGate->release(true, true);
    run(pipeline, now() + 200ms);
    check(pipeline.drop().wait_for(5s) == std::future_status::ready, "drop completes after late releases");
  }

  void dropWhileHanging(const std::string& file) {
    for (const bool failOnRelease : {false, true}) {
      std::filesystem::remove(file);
      auto micGate = std::make_shared<GateState>(true);
      RecordingPipeline::Setup s = setup(file, "30/1");
      s.soundSource = [micGate](bool isMicrophone) { return makeAudioGate(isMicrophone, micGate); };
      RecordingPipeline pipeline(std::move(s));
      const Time start = begin(pipeline);
      run(pipeline, start + 200ms);
      timedMs("dropWhileHanging setSound", [&] { pipeline.setSound({.microphone = true, .computer = false}); });
      check(micGate->waitEntered(), "microphone gate entered before drop");
      check(std::filesystem::exists(file), "file exists before drop");
      std::atomic<bool> afterRan = false;
      std::future<void> dropped;
      timedMs("dropWhileHanging drop", [&] {
        dropped = pipeline.drop([file, &afterRan] {
          afterRan = true;
          std::error_code ec;
          std::filesystem::remove(file, ec);
        });
      });
      check(dropped.wait_for(0s) != std::future_status::ready, "teardown waits for hanging bin");
      check(!afterRan.load() && std::filesystem::exists(file), "file remains until teardown ends");
      micGate->release(failOnRelease, failOnRelease);
      check(dropped.wait_for(5s) == std::future_status::ready, "teardown finishes after release");
      check(afterRan.load() && !std::filesystem::exists(file), "file removed after teardown");
    }
  }

  std::set<std::string> loadedPlugins() {
    std::set<std::string> plugins;
    std::ifstream maps("/proc/self/maps");
    for (std::string line; std::getline(maps, line);) {
      if (const std::size_t at = line.find("/gstreamer-1.0/"); at != std::string::npos) {
        plugins.insert(line.substr(at + std::string_view("/gstreamer-1.0/").size()));
      }
    }
    return plugins;
  }

  // The recorder prepares on a thread of its own and starts on the main one.
  void nothingLeftToLoad(const std::string& file) {
    RecordingPipeline pipeline(setup(file, "30/1"));
    const std::set<std::string> before = loadedPlugins();
    check(pipeline.start().empty(), "it starts");
    for (const std::string& plugin : loadedPlugins()) {
      check(before.contains(plugin), "start() reads a plugin from the disk: " + plugin);
    }
    check(pipeline.drop().wait_for(5s) == std::future_status::ready, "teardown finishes");
  }

  void hangingPicture(const std::string& file) {
    registerGateFactory();
    for (const bool failOnRelease : {false, true}) {
      std::filesystem::remove(file);
      auto picGate = std::make_shared<GateState>(true);
      RecordingPipeline::Setup s = setup(file, "30/1");
      s.source = [picGate](const RecordingPipeline::Make& make) {
        GstElement* gate = make("testgate");
        GstElement* src = gstreamer().gst_element_factory_make("videotestsrc", nullptr);
        gstreamer().gst_util_set_object_arg(G_OBJECT(src), "pattern", "ball");
        g_object_set(src, "is-live", TRUE, nullptr);
        attachGate(gate, src, picGate);
        GstElement* filter = make("capsfilter");
        gstreamer().gst_util_set_object_arg(G_OBJECT(filter), "caps", "video/x-raw,width=320,height=180,framerate=30/1");
        return std::vector<GstElement*>{gate, filter};
      };
      RecordingPipeline pipeline(std::move(s));
      const std::string err = startWithinLimit(pipeline, "hangingPicture start");
      check(err.empty(), "start returns empty: " + err);
      check(picGate->waitEntered(), "picture gate entered READY->PAUSED");
      if (failOnRelease) {
        picGate->release(true, true);
        check(waitFor<PipelineBroke>(pipeline, 5s).has_value(), "failed picture start reports PipelineBroke");
        check(pipeline.drop().wait_for(5s) == std::future_status::ready, "drop completes after failure");
        continue;
      }
      timedMs("hangingPicture setSound", [&] { pipeline.setSound({.microphone = true, .computer = true}); });
      timedMs("hangingPicture pause", [&] { pipeline.pause(now()); });
      timedMs("hangingPicture resume", [&] { pipeline.resume(now()); });
      timedMs("hangingPicture endFile", [&] { pipeline.endFile(now()); });
      timedMs("hangingPicture dispatch", [&] {
        for (const Event& event : pipeline.dispatch()) {
          check(!std::holds_alternative<Started>(event), "no Started while picture source hangs");
        }
      });
      std::atomic<bool> afterRan = false;
      std::future<void> dropped;
      timedMs("hangingPicture drop", [&] { dropped = pipeline.drop([&afterRan] { afterRan = true; }); });
      check(!afterRan.load(), "after does not run before picture gate release");
      picGate->release(false, false);
      check(dropped.wait_for(5s) == std::future_status::ready, "teardown finishes after picture release");
      check(afterRan.load(), "after ran after teardown");
    }
  }

  void randomOrders(const std::string& file) {
    registerGateFactory();
    double maxStart = 0.0;
    double maxSound = 0.0;
    double maxPause = 0.0;
    double maxResume = 0.0;
    double maxEnd = 0.0;
    double maxDispatch = 0.0;
    double maxDrop = 0.0;

    for (unsigned seed = 0; seed < 12; ++seed) {
      std::mt19937 rng(seed);
      const std::string path = file + "." + std::to_string(seed) + ".mp4";
      std::filesystem::remove(path);

      struct PendingGate {
        std::shared_ptr<GateState> state;
        bool isMic = false;
        bool isPic = false;
        bool active = true;
        bool failOnRelease = false;
        bool errorOnRelease = false;
        bool lostSeen = false;
        bool released = false;
      };

      std::mutex gatesMutex;
      std::vector<std::shared_ptr<PendingGate>> gates;
      auto picGate = std::make_shared<GateState>((rng() % 3U) == 0U);
      const bool picFail = picGate->block && (rng() % 2U) == 0U;
      gates.push_back(
          std::make_shared<PendingGate>(PendingGate{
              .state = picGate, .isMic = false, .isPic = true, .failOnRelease = picFail, .errorOnRelease = picFail
          })
      );

      std::shared_ptr<PendingGate> activeMic;
      std::shared_ptr<PendingGate> activeComp;
      bool started = false;
      bool endCalled = false;
      bool ended = false;
      bool dropped = false;
      bool broke = false;
      std::atomic<bool> afterRan = false;
      std::future<void> dropFuture;

      RecordingPipeline::Setup s = setup(path, "30/1");
      s.source = [picGate](const RecordingPipeline::Make& make) {
        GstElement* gate = make("testgate");
        GstElement* src = gstreamer().gst_element_factory_make("videotestsrc", nullptr);
        gstreamer().gst_util_set_object_arg(G_OBJECT(src), "pattern", "ball");
        g_object_set(src, "is-live", TRUE, nullptr);
        attachGate(gate, src, picGate);
        GstElement* filter = make("capsfilter");
        gstreamer().gst_util_set_object_arg(G_OBJECT(filter), "caps", "video/x-raw,width=160,height=90,framerate=30/1");
        return std::vector<GstElement*>{gate, filter};
      };
      s.soundSource = [&](bool isMicrophone) {
        const unsigned mode = rng() % 4U;
        auto state = std::make_shared<GateState>(mode != 0U);
        auto entry = std::make_shared<PendingGate>(PendingGate{
            .state = state,
            .isMic = isMicrophone,
            .isPic = false,
            .active = true,
            .failOnRelease = mode >= 2U,
            .errorOnRelease = mode == 3U,
        });
        {
          const std::scoped_lock lock(gatesMutex);
          gates.push_back(entry);
          if (isMicrophone) {
            activeMic = entry;
          } else {
            activeComp = entry;
          }
        }
        return makeAudioGate(isMicrophone, state);
      };

      RecordingPipeline pipeline(std::move(s));
      const auto measure = [&](double& maxSlot, const char* what, auto&& fn) {
        const Time t0 = now();
        fn();
        const double ms = msSince(t0);
        maxSlot = std::max(maxSlot, ms);
        check(ms <= 50.0, std::format("seed {} {} took {:.2f} ms", seed, what, ms));
      };

      const auto drain = [&] {
        std::vector<Event> events;
        measure(maxDispatch, "dispatch", [&] { events = pipeline.dispatch(); });
        for (const Event& event : events) {
          if (std::holds_alternative<Started>(event)) {
            started = true;
          } else if (std::holds_alternative<FileEnded>(event)) {
            ended = true;
          } else if (std::holds_alternative<PipelineBroke>(event)) {
            broke = true;
            if (!picFail) {
              check(false, std::format("seed {} unexpected PipelineBroke: {}", seed, std::get<PipelineBroke>(event).reason));
            }
          } else if (const auto* lost = std::get_if<SoundLost>(&event)) {
            check(!endCalled, std::format("seed {} SoundLost after endFile", seed));
            auto& active = lost->sound.microphone ? activeMic : activeComp;
            check(active != nullptr && active->active, std::format("seed {} late SoundLost for retired source", seed));
            if (active != nullptr) {
              check(!active->lostSeen, std::format("seed {} duplicate SoundLost", seed));
              active->lostSeen = true;
              active->active = false;
            }
          }
        }
      };

      const std::string err = startWithinLimit(pipeline, std::format("seed {} start", seed), &maxStart);
      check(err.empty(), std::format("seed {} start error: {}", seed, err));
      if (!picGate->block) {
        const auto sEvent = waitFor<Started>(pipeline, 5s);
        check(sEvent.has_value(), std::format("seed {} started", seed));
        started = sEvent.has_value();
      } else {
        check(picGate->waitEntered(), std::format("seed {} pic gate entered", seed));
      }

      Sound sound{};
      for (int step = 0; step < 20 && !dropped; ++step) {
        switch (rng() % 7U) {
        case 0:
        case 1: {
          const Sound next{.microphone = (rng() % 2U) == 0U, .computer = (rng() % 2U) == 0U};
          if (!next.microphone && activeMic != nullptr) {
            activeMic->active = false;
          }
          if (!next.computer && activeComp != nullptr) {
            activeComp->active = false;
          }
          sound = next;
          measure(maxSound, "setSound", [&] { pipeline.setSound(sound); });
          break;
        }
        case 2:
          measure(maxPause, "pause", [&] { pipeline.pause(now()); });
          break;
        case 3:
          measure(maxResume, "resume", [&] { pipeline.resume(now()); });
          break;
        case 4: {
          const auto it = std::ranges::find_if(gates, [](const auto& g) { return g->state->block && !g->released; });
          if (it != gates.end()) {
            const auto g = *it;
            if (g->state->waitEntered(100ms)) {
              g->released = true;
              g->state->release(g->failOnRelease, g->errorOnRelease);
            }
          } else if (activeMic != nullptr && activeMic->active && activeMic->state->isEntered()) {
            activeMic->state->postErrorNow("mid-stream mic failure");
          }
          break;
        }
        case 5:
          if (!ended && started) {
            endCalled = true;
            ended = true;
            measure(maxEnd, "endFile", [&] { pipeline.endFile(now()); });
            check(waitFor<FileEnded>(pipeline, 5s).has_value(), std::format("seed {} FileEnded in time", seed));
          } else if (!endCalled) {
            endCalled = true;
            measure(maxEnd, "endFile-starting", [&] { pipeline.endFile(now()); });
          }
          break;
        default:
          dropped = true;
          measure(maxDrop, "drop", [&] {
            dropFuture = pipeline.drop([path, &afterRan] {
              afterRan = true;
              std::error_code ec;
              std::filesystem::remove(path, ec);
            });
          });
          break;
        }
        if (!dropped) {
          drain();
        }
      }

      if (!dropped) {
        if (!ended && started && !broke) {
          endCalled = true;
          ended = true;
          measure(maxEnd, "final-endFile", [&] { pipeline.endFile(now()); });
          check(waitFor<FileEnded>(pipeline, 5s).has_value(), std::format("seed {} final FileEnded in time", seed));
        }
        // Release gates only after endFile to exercise late success/failure after end.
        for (const auto& g : gates) {
          if (g->state->block && !g->released) {
            g->released = true;
            g->state->release(g->failOnRelease, g->errorOnRelease);
          }
        }
        drain();
        measure(maxDrop, "final-drop", [&] {
          dropFuture = pipeline.drop([path, &afterRan] {
            afterRan = true;
            std::error_code ec;
            std::filesystem::remove(path, ec);
          });
        });
      } else {
        const bool anyBlocked = std::ranges::any_of(gates, [](const auto& g) { return g->state->block && !g->released; });
        if (anyBlocked) {
          const bool stillEntered =
              std::ranges::any_of(gates, [](const auto& g) { return g->state->block && !g->released && g->state->isEntered(); });
          if (stillEntered) {
            check(!afterRan.load(), std::format("seed {} after ran while gate still blocked", seed));
          }
        }
        for (const auto& g : gates) {
          if (g->state->block && !g->released) {
            g->released = true;
            g->state->release(g->failOnRelease, g->errorOnRelease);
          }
        }
      }
      check(dropFuture.wait_for(5s) == std::future_status::ready, std::format("seed {} teardown completed", seed));
      check(afterRan.load() && !std::filesystem::exists(path), std::format("seed {} after removed file", seed));
    }
    std::println(
        "  random max ms: start={:.2f} setSound={:.2f} pause={:.2f} resume={:.2f} endFile={:.2f} dispatch={:.2f} "
        "drop={:.2f}",
        maxStart, maxSound, maxPause, maxResume, maxEnd, maxDispatch, maxDrop
    );
  }

} // namespace

int main() {
  gstreamer().gst_init(nullptr, nullptr);
  // In a process of its own: a part that is loaded here is loaded in every case, and hides what start() loads.
  if (const pid_t child = fork(); child == 0) {
    for (const char* factory : {"x264enc", "h264parse", "mp4mux", "audiomixer", "opusenc", "videocrop"}) {
      if (gstreamer().gst_element_factory_make(factory, nullptr) == nullptr) {
        std::println(stderr, "skipped: no {}", factory);
        _exit(kSkipped);
      }
    }
    _exit(0);
  } else {
    int status = 0;
    waitpid(child, &status, 0);
    if (WIFEXITED(status) && WEXITSTATUS(status) == kSkipped) {
      return kSkipped;
    }
  }
  // The test's own picture source and encoder, in place of the recorder's.
  for (const char* factory : {"x264enc", "videoconvertscale", "videotestsrc"}) {
    if (GstElement* element = gstreamer().gst_element_factory_make(factory, nullptr); element != nullptr) {
      gstreamer().gst_object_unref(element);
    }
  }
  if (std::system("ffprobe -version > /dev/null 2>&1 && ffmpeg -version > /dev/null 2>&1") != 0) {
    std::println("skipped: no ffprobe");
    return kSkipped;
  }
  const char* kept = std::getenv("RECORDINGS_OUT");
  const std::filesystem::path folder =
      kept != nullptr ? kept : std::filesystem::temp_directory_path() / std::format("recording-test-{}", getpid());
  std::filesystem::create_directories(folder);

  const std::array cases{
      std::pair{"sounds", &sounds},
      std::pair{"pauses", &pauses},
      std::pair{"still", &still},
      std::pair{"crash", &crash},
      std::pair{"crash, few pictures", &crashStill},
      std::pair{"full disk", &fullDisk},
      std::pair{"early", &early},
      std::pair{"crop", &crop},
      std::pair{"gone", &gone},
      std::pair{"resized", &resized},
      std::pair{"hanging sound", &hangingSound},
      std::pair{"switch while hanging", &switchWhileHanging},
      std::pair{"release after end", &releaseAfterEnd},
      std::pair{"drop while hanging", &dropWhileHanging},
      std::pair{"nothing left to load", &nothingLeftToLoad},
      std::pair{"hanging picture", &hangingPicture},
      std::pair{"random", &randomOrders},
  };
  std::vector<pid_t> children;
  for (const auto& [name, body] : cases) {
    const pid_t child = fork();
    if (child == 0) {
      g_case = name;
      body((folder / (std::string(name) + ".mp4")).string());
      _exit(g_failures == 0 ? 0 : 1);
    }
    children.push_back(child);
  }
  bool ok = true;
  for (std::size_t i = 0; i < children.size(); ++i) {
    int status = 0;
    waitpid(children[i], &status, 0);
    if (status != 0) {
      ok = false;
      std::println(
          stderr, "FAIL {} ({})", cases[i].first, WIFSIGNALED(status) ? strsignal(WTERMSIG(status)) : "see above"
      );
    }
  }
  if (kept == nullptr) {
    std::filesystem::remove_all(folder);
  }
  if (ok) {
    std::println("recording pipeline: all passed");
  }
  return ok ? 0 : 1;
}
