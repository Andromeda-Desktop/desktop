#include "capture/recording_pipeline.h"

#include "system/gstreamer_api.h"
#include "capture/recording_elements.h"
#include "capture/recording_parts.h"
#include "capture/recording_timeline.h"
#include "core/blocking_pool.h"
#include "core/log.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <variant>

using recording::Time;
using namespace std::chrono_literals;

namespace {

  constexpr Logger kLog("recording");

  // A part of the file. All parts written before a crash play.
  constexpr guint kPartMs = 1000;
  // A picture that stands on its own: the longest wait for the start of a part, a cut, or a replay.
  constexpr Time kKeyEvery = 2s;
  // The encoder may be this far behind; then the oldest waiting picture is left out. The desktop never waits.
  constexpr guint kWaitingPictures = 4;
  constexpr int kRate = 48000;
  constexpr int kChannels = 2;
  // How late sound may reach the mixer, also from a source that is switched on in the middle.
  constexpr std::uint64_t kSoundLatency = 100'000'000;

  constexpr const char* kStarted = "andromeda-recording-started";
  constexpr const char* kSourceEnded = "andromeda-recording-source-ended";
  constexpr const char* kStartDone = "andromeda-recording-start-done";
  constexpr const char* kSoundOpenDone = "andromeda-recording-sound-open-done";
  constexpr const char* kSoundJobDone = "andromeda-recording-sound-job-done";

  template <class... F> struct Overload : F... {
    using F::operator()...;
  };

  Time timeOf(GstClockTime time) { return Time(static_cast<std::int64_t>(time)); }

  class BufferRef {
  public:
    BufferRef() = default;
    explicit BufferRef(GstBuffer* buffer) : m_buffer(gstreamer().gst_buffer_ref(buffer)) {}
    BufferRef(BufferRef&& other) noexcept : m_buffer(std::exchange(other.m_buffer, nullptr)) {}
    BufferRef& operator=(BufferRef&& other) noexcept {
      std::swap(m_buffer, other.m_buffer);
      return *this;
    }
    ~BufferRef() {
      if (m_buffer != nullptr) {
        gstreamer().gst_buffer_unref(m_buffer);
      }
    }
    BufferRef(const BufferRef&) = delete;
    BufferRef& operator=(const BufferRef&) = delete;

    explicit operator bool() const { return m_buffer != nullptr; }
    [[nodiscard]] GstBuffer* get() const { return m_buffer; }

  private:
    GstBuffer* m_buffer = nullptr;
  };

  // The buffer with a place in the video; the pixels or samples are shared.
  GstBuffer* placed(GstBuffer* buffer, Time at, std::optional<Time> duration) {
    auto* out = reinterpret_cast<GstBuffer*>(
        gstreamer().gst_mini_object_make_writable(reinterpret_cast<GstMiniObject*>(buffer))
    );
    GST_BUFFER_PTS(out) = static_cast<GstClockTime>(at.count());
    GST_BUFFER_DTS(out) = GST_CLOCK_TIME_NONE;
    GST_BUFFER_DURATION(out) =
        duration.has_value() ? static_cast<GstClockTime>(duration->count()) : GST_CLOCK_TIME_NONE;
    return out;
  }

} // namespace

struct RecordingPipeline::Impl : std::enable_shared_from_this<Impl> {
  explicit Impl(Setup s) : setup(std::move(s)) {}

  // ---- building --------------------------------------------------------------------------------------------------

  static GstCaps* samples() {
    return gstreamer().gst_caps_new_simple(
        "audio/x-raw", "format", G_TYPE_STRING, "F32LE", "layout", G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT,
        kRate, "channels", G_TYPE_INT, kChannels, nullptr
    );
  }

  std::string fail(const std::string& why) {
    if (bus != nullptr) {
      gstreamer().gst_object_unref(bus);
      bus = nullptr;
    }
    if (pipeline != nullptr) {
      gstreamer().gst_object_unref(pipeline);
      pipeline = nullptr;
    }
    if (clock != nullptr) {
      gstreamer().gst_object_unref(clock);
      clock = nullptr;
    }
    busFd = -1;
    pictureSources.clear();
    silence = nullptr;
    mixer = nullptr;
    size = nullptr;
    return make->missing().empty() ? why : "missing GStreamer element " + make->missing();
  }

  std::string start() {
    pipeline = gstreamer().gst_pipeline_new("recorder");
    make.emplace(pipeline);
    // The clock that events are given in, whatever the sources would rather use.
    clock = gstreamer().gst_system_clock_obtain();
    gstreamer().gst_pipeline_use_clock(GST_PIPELINE_CAST(pipeline), clock);

    std::vector<GstElement*> video = setup.source([this](const char* factory) { return make->add(factory); });
    pictureSources = video;
    GstElement* waiting = make->add("queue");
    if (waiting != nullptr) {
      g_object_set(
          waiting, "max-size-buffers", kWaitingPictures, "max-size-bytes", 0U, "max-size-time", G_GUINT64_CONSTANT(0),
          nullptr
      );
      gstreamer().gst_util_set_object_arg(G_OBJECT(waiting), "leaky", "downstream");
      g_signal_connect(
          waiting, "overrun", G_CALLBACK(+[](GstElement*, gpointer self) { ++static_cast<Impl*>(self)->dropped; }), this
      );
    }
    video.push_back(waiting);

    recording::VideoEncoder encoder = addVideoEncoder(*make, setup.testParts);
    if (encoder.chain.empty()) {
      return fail("nothing here can encode H.264 video");
    }
    GstElement* crop = nullptr;
    if (setup.crop.has_value()) {
      // A region is cut out of a system-memory copy: vapostproc ignores crop metadata on VA surfaces.
      crop = make->add("videocrop");
      video.insert(video.end(), {make->add(encoder.convert), make->only(recording::ElementMaker::nv12(nullptr)), crop});
    }
    GstElement* mux = make->add("mp4mux");
    GstElement* sink = make->add("filesink");
    if (mux == nullptr || sink == nullptr) {
      return fail("");
    }
    g_object_set(mux, "fragment-duration", kPartMs, nullptr);
    gstreamer().gst_util_set_object_arg(G_OBJECT(mux), "fragment-mode", "first-moov-then-finalise");
    // Straight to the file: a video of a still screen is so small that seconds of it would wait in a buffer.
    gstreamer().gst_util_set_object_arg(G_OBJECT(sink), "buffer-mode", "unbuffered");
    g_object_set(sink, "location", setup.file.c_str(), "sync", FALSE, "async", FALSE, nullptr);
    if (encoder.fit != nullptr && encoder.size != nullptr) {
      size = encoder.size;
      g_object_set(encoder.fit, "add-borders", TRUE, nullptr);
      probe(encoder.fit, "sink", GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, onSize);
    }
    video.append_range(encoder.chain);
    video.insert(video.end(), {make->add("queue"), mux, sink});
    if (!recording::ElementMaker::link(video)) {
      return fail("the recording pipeline cannot link");
    }
    if (crop != nullptr) {
      probe(crop, "sink", GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, onCropCaps);
    }
    probe(
        waiting, "sink", static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM),
        onVideo
    );
    probe(waiting, "src", GST_PAD_PROBE_TYPE_EVENT_UPSTREAM, onAskedAgain);
    probe(mux, "src", GST_PAD_PROBE_TYPE_BUFFER, onWritten);
    if (!buildSound(mux)) {
      return fail("the recording's sound cannot link");
    }

    bus = gstreamer().gst_element_get_bus(pipeline);
    GPollFD poll{};
    gstreamer().gst_bus_get_pollfd(bus, &poll);
    busFd = poll.fd;
    pipelinePhase = PipelinePhase::Starting;
    startThread = std::thread([impl = shared_from_this()] {
      bool ok = false;
      if (!impl->tearingDown.load()) {
        ok = gstreamer().gst_element_set_state(impl->pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
      }
      if (!impl->tearingDown.load()) {
        impl->postStructure(gstreamer().gst_structure_new(kStartDone, "ok", G_TYPE_BOOLEAN, ok ? TRUE : FALSE, nullptr));
      }
    });
    return {};
  }

  struct SoundEncoder {
    GstElement* element = nullptr;
    bool opus = false;
  };
  static SoundEncoder addSoundEncoder(recording::ElementMaker& make) {
    // AAC plays everywhere but its encoder is in gst-plugins-bad; Opus is in gst-plugins-base.
    if (GstElement* aac = make.first({"fdkaacenc"}); aac != nullptr) {
      return {.element = aac};
    }
    GstElement* element = make.first({"opusenc"});
    return {.element = element, .opus = element != nullptr};
  }

  // One sound track for the whole video: silence that never ends, with the microphone and the computer's sound mixed
  // in while they are on. Without an encoder for it the video has no sound.
  bool buildSound(GstElement* mux) {
    const SoundEncoder sound = addSoundEncoder(*make);
    GstElement* encoder = sound.element;
    opus = sound.opus;
    if (encoder == nullptr) {
      kLog.warn("no encoder for sound: the video is silent");
      return true;
    }
    silence = make->add("audiotestsrc");
    mixer = make->add("audiomixer");
    if (silence == nullptr || mixer == nullptr) {
      return false;
    }
    gstreamer().gst_util_set_object_arg(G_OBJECT(silence), "wave", "silence");
    g_object_set(silence, "is-live", TRUE, "samplesperbuffer", kRate / 100, nullptr);
    g_object_set(mixer, "latency", kSoundLatency, "min-upstream-latency", kSoundLatency, nullptr);
    GstElement* mixed = make->add("queue");
    if (!recording::ElementMaker::link(
            {silence, make->only(samples()), mixer, make->only(samples()), mixed, make->add("audioconvert"),
             make->add("audioresample"), encoder, make->add("queue"), mux}
        )) {
      return false;
    }
    probe(mixed, "sink", GST_PAD_PROBE_TYPE_BUFFER, onSound);
    return true;
  }

  void probe(GstElement* element, const char* name, GstPadProbeType type, GstPadProbeCallback callback) {
    GstPad* pad = gstreamer().gst_element_get_static_pad(element, name);
    gstreamer().gst_pad_add_probe(pad, type, callback, this, nullptr);
    gstreamer().gst_object_unref(pad);
  }

  // ---- sound sources ---------------------------------------------------------------------------------------------

  struct SoundBin {
    std::uint64_t token = 0;
    GstElement* bin = nullptr;
  };
  struct SoundClosed {};
  // The mixer waits for every source it has, so one that may never deliver is kept apart, its outlet blocked.
  struct SoundOpening {
    SoundBin active;
    GstPad* outlet = nullptr;
    gulong block = 0;
  };
  struct SoundOpen {
    SoundBin active;
    GstPad* mixerPad = nullptr;
  };
  using SoundState = std::variant<SoundClosed, SoundOpening, SoundOpen>;

  struct SoundWantOn {};
  struct SoundWantOff {};
  struct SoundOpened {
    std::uint64_t token = 0;
    bool ok = false;
  };
  struct SoundErrored {
    GstElement* bin = nullptr;
    std::string reason;
  };
  using SoundEvent = std::variant<SoundWantOn, SoundWantOff, SoundOpened, SoundErrored>;

  struct SoundJob {
    std::uint64_t token = 0;
    GstElement* bin = nullptr;
    std::mutex mutex;
    std::condition_variable cv;
    bool retired = false;
    std::atomic<bool> finished = false;
    std::thread thread;

    bool isRetired() {
      const std::scoped_lock lock(mutex);
      return retired;
    }
    void retire() {
      {
        const std::scoped_lock lock(mutex);
        retired = true;
      }
      cv.notify_one();
    }
    void waitUntilRetired() {
      std::unique_lock lock(mutex);
      cv.wait(lock, [this] { return retired; });
    }
  };

  void transitionSound(SoundState& state, const SoundEvent& event, bool isMicrophone) {
    std::visit(
        Overload{
            [&](SoundClosed&, const SoundWantOn&) { open(state, isMicrophone); },
            [&](SoundOpening&, const SoundWantOn&) {},
            [&](SoundOpen&, const SoundWantOn&) {},
            [&](SoundClosed&, const SoundWantOff&) {},
            [&](SoundOpening& s, const SoundWantOff&) {
              retire(s.active);
              state = SoundClosed{};
            },
            [&](SoundOpen& s, const SoundWantOff&) {
              leaveMixer(s.mixerPad);
              retire(s.active);
              state = SoundClosed{};
            },
            [&](SoundClosed&, const SoundOpened&) {},
            [&](SoundOpening& s, const SoundOpened& e) {
              if (s.active.token != e.token) {
                return;
              }
              if (GstPad* mixerPad = e.ok ? joinMixer(s) : nullptr; mixerPad != nullptr) {
                state = SoundOpen{.active = s.active, .mixerPad = mixerPad};
                return;
              }
              retire(s.active);
              state = SoundClosed{};
              emitSoundLost(isMicrophone, "it cannot be opened");
            },
            [&](SoundOpen&, const SoundOpened&) {},
            [&](SoundClosed&, const SoundErrored&) {},
            [&](SoundOpening& s, const SoundErrored& e) {
              if (s.active.bin != e.bin) {
                return;
              }
              retire(s.active);
              state = SoundClosed{};
              emitSoundLost(isMicrophone, e.reason);
            },
            [&](SoundOpen& s, const SoundErrored& e) {
              if (s.active.bin != e.bin) {
                return;
              }
              leaveMixer(s.mixerPad);
              retire(s.active);
              state = SoundClosed{};
              emitSoundLost(isMicrophone, e.reason);
            },
        },
        state, event
    );
  }

  void open(SoundState& state, bool isMicrophone) {
    if (mixer == nullptr || pipeline == nullptr || ending || tearingDown.load()) {
      return;
    }
    GstElement* bin = gstreamer().gst_bin_new(nullptr);
    GstElement* from = setup.soundSource ? setup.soundSource(isMicrophone)
                                         : make->add(setup.testParts ? "audiotestsrc" : "pipewiresrc", bin);
    if (setup.soundSource && from != nullptr) {
      gstreamer().gst_bin_add(GST_BIN_CAST(bin), from);
    } else if (from != nullptr && setup.testParts) {
      g_object_set(from, "is-live", TRUE, "freq", isMicrophone ? 3000.0 : 440.0, "volume", 0.3, nullptr);
    } else if (from != nullptr) {
      // Without a target PipeWire gives the default microphone, or the monitor of the default output: what is heard.
      GstStructure* props = gstreamer().gst_structure_new(
          "props", "node.name", G_TYPE_STRING, isMicrophone ? "andromeda-recorder-microphone" : "andromeda-recorder",
          "stream.capture.sink", G_TYPE_STRING, isMicrophone ? "false" : "true", nullptr
      );
      g_object_set(from, "stream-properties", props, "do-timestamp", TRUE, nullptr);
      gstreamer().gst_structure_free(props);
    }
    GstElement* outlet = make->only(samples(), bin);
    const bool linked = recording::ElementMaker::link(
        {from, make->add("queue", bin), make->add("audioconvert", bin), make->add("audioresample", bin), outlet}
    );
    if (!linked) {
      gstreamer().gst_object_unref(bin);
      emitSoundLost(
          isMicrophone, make->missing().empty() ? "it cannot be opened" : "missing GStreamer element " + make->missing()
      );
      return;
    }
    GstPad* inner = gstreamer().gst_element_get_static_pad(outlet, "src");
    GstPad* outer = gstreamer().gst_ghost_pad_new("src", inner);
    gstreamer().gst_object_unref(inner);
    gstreamer().gst_element_add_pad(bin, outer);
    const gulong block = gstreamer().gst_pad_add_probe(
        outer, GST_PAD_PROBE_TYPE_BLOCK_DOWNSTREAM,
        +[](GstPad*, GstPadProbeInfo*, gpointer) { return GST_PAD_PROBE_OK; }, nullptr, nullptr
    );
    // Lock before adding so parent state changes never block on or alter a sound bin.
    gstreamer().gst_element_set_locked_state(bin, TRUE);
    gstreamer().gst_bin_add(GST_BIN_CAST(pipeline), bin);
    const std::uint64_t token = ++nextSoundToken;
    auto job = std::make_shared<SoundJob>();
    job->token = token;
    job->bin = static_cast<GstElement*>(gstreamer().gst_object_ref(bin));
    soundJobs.emplace(token, job);
    state = SoundOpening{.active = {.token = token, .bin = bin}, .outlet = outer, .block = block};
    job->thread = std::thread([impl = shared_from_this(), job, isMicrophone] {
      bool ok = false;
      if (!job->isRetired()) {
        ok = gstreamer().gst_element_set_state(job->bin, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
      }
      if (!job->isRetired()) {
        impl->postStructure(gstreamer().gst_structure_new(
            kSoundOpenDone, "token", G_TYPE_UINT64, static_cast<guint64>(job->token), "microphone", G_TYPE_BOOLEAN,
            isMicrophone ? TRUE : FALSE, "ok", G_TYPE_BOOLEAN, ok ? TRUE : FALSE, nullptr
        ));
        job->waitUntilRetired();
      }
      gstreamer().gst_element_set_state(job->bin, GST_STATE_NULL);
      gstreamer().gst_bin_remove(GST_BIN_CAST(impl->pipeline), job->bin);
      job->finished.store(true);
      if (!impl->tearingDown.load()) {
        impl->postStructure(
            gstreamer().gst_structure_new(kSoundJobDone, "token", G_TYPE_UINT64, static_cast<guint64>(job->token), nullptr)
        );
      }
    });
  }

  // The source's pad in the mixer, null when they do not fit.
  GstPad* joinMixer(const SoundOpening& opening) {
    GstPad* mixerPad = gstreamer().gst_element_request_pad_simple(mixer, "sink_%u");
    if (mixerPad == nullptr) {
      return nullptr;
    }
    if (gstreamer().gst_pad_link(opening.outlet, mixerPad) != GST_PAD_LINK_OK) {
      leaveMixer(mixerPad);
      return nullptr;
    }
    gstreamer().gst_pad_remove_probe(opening.outlet, opening.block);
    return mixerPad;
  }

  // Wakes a source that waits for the mixer, so the source can stop.
  void leaveMixer(GstPad* mixerPad) {
    gstreamer().gst_element_release_request_pad(mixer, mixerPad);
    gstreamer().gst_object_unref(mixerPad);
  }

  void retire(const SoundBin& active) {
    if (const auto it = soundJobs.find(active.token); it != soundJobs.end()) {
      it->second->retire();
    }
  }

  void reapFinishedSoundJobs() {
    for (auto it = soundJobs.begin(); it != soundJobs.end();) {
      if (it->second->finished.load()) {
        if (it->second->thread.joinable()) {
          it->second->thread.join();
        }
        gstreamer().gst_object_unref(it->second->bin);
        it = soundJobs.erase(it);
      } else {
        ++it;
      }
    }
  }

  void emitSoundLost(bool isMicrophone, const std::string& reason) {
    if (ending || tearingDown.load()) {
      return;
    }
    pending.push_back(
        recording::SoundLost{
            .id = setup.id, .sound = {.microphone = isMicrophone, .computer = !isMicrophone}, .reason = reason
        }
    );
  }

  void launchEndThread() {
    if (endThread.joinable()) {
      return;
    }
    GstElement* picSrc = !pictureSources.empty() && pictureSources.front() != nullptr
        ? static_cast<GstElement*>(gstreamer().gst_object_ref(pictureSources.front()))
        : nullptr;
    GstElement* sil = silence != nullptr ? static_cast<GstElement*>(gstreamer().gst_object_ref(silence)) : nullptr;
    std::vector<GstPad*> openPads;
    for (const SoundState* state : {&microphone, &computer}) {
      if (const auto* openSound = std::get_if<SoundOpen>(state)) {
        openPads.push_back(static_cast<GstPad*>(gstreamer().gst_object_ref(openSound->mixerPad)));
      }
    }
    endThread = std::thread([impl = shared_from_this(), picSrc, sil, openPads = std::move(openPads)] {
      if (!impl->tearingDown.load()) {
        if (picSrc != nullptr) {
          gstreamer().gst_element_send_event(picSrc, gstreamer().gst_event_new_eos());
        }
        if (sil != nullptr && !impl->tearingDown.load()) {
          gstreamer().gst_element_send_event(sil, gstreamer().gst_event_new_eos());
        }
        for (GstPad* pad : openPads) {
          if (!impl->tearingDown.load()) {
            gstreamer().gst_pad_send_event(pad, gstreamer().gst_event_new_eos());
          }
        }
      }
      if (picSrc != nullptr) {
        gstreamer().gst_object_unref(picSrc);
      }
      if (sil != nullptr) {
        gstreamer().gst_object_unref(sil);
      }
      for (GstPad* pad : openPads) {
        gstreamer().gst_object_unref(pad);
      }
    });
  }

  void endFile(Time at) {
    if (pipeline == nullptr || ending || tearingDown.load()) {
      return;
    }
    ending = true;
    {
      // What is captured until the end arrives does not count.
      const std::scoped_lock lock(mutex);
      if (timeline.has_value()) {
        const Time end = running(at);
        timeline->pause(end);
        ended = end;
      }
    }
    if (std::holds_alternative<SoundOpening>(microphone)) {
      transitionSound(microphone, SoundWantOff{}, true);
    }
    if (std::holds_alternative<SoundOpening>(computer)) {
      transitionSound(computer, SoundWantOff{}, false);
    }
    if (pipelinePhase == PipelinePhase::Starting) {
      endRequested = true;
      return;
    }
    if (pipelinePhase == PipelinePhase::Running) {
      launchEndThread();
    }
  }

  // ---- capture threads -------------------------------------------------------------------------------------------

  static GstPadProbeReturn onVideo(GstPad* pad, GstPadProbeInfo* info, gpointer self) {
    return static_cast<Impl*>(self)->video(pad, info);
  }
  static GstPadProbeReturn onSound(GstPad* pad, GstPadProbeInfo* info, gpointer self) {
    return static_cast<Impl*>(self)->sound(pad, info);
  }

  // The size of the video is set with the first picture, and GStreamer then asks every element before it whether it
  // wants another format. PipeWire's source would answer by leaving its stream and joining it again, which ends the
  // pictures. The converter takes any picture, so the question stops here.
  static GstPadProbeReturn onAskedAgain(GstPad* /*pad*/, GstPadProbeInfo* info, gpointer /*self*/) {
    return GST_EVENT_TYPE(GST_PAD_PROBE_INFO_EVENT(info)) == GST_EVENT_RECONFIGURE ? GST_PAD_PROBE_DROP
                                                                                   : GST_PAD_PROBE_OK;
  }

  static GstPadProbeReturn onWritten(GstPad* /*pad*/, GstPadProbeInfo* info, gpointer /*self*/) {
    auto* buffer = reinterpret_cast<GstBuffer*>(
        gstreamer().gst_mini_object_make_writable(reinterpret_cast<GstMiniObject*>(GST_PAD_PROBE_INFO_BUFFER(info)))
    );
    GST_PAD_PROBE_INFO_DATA(info) = buffer;
    GstMapInfo map;
    if (gstreamer().gst_buffer_map(buffer, &map, GST_MAP_READWRITE)) {
      completeRecordingParts({map.data, map.size});
      gstreamer().gst_buffer_unmap(buffer, &map);
    }
    return GST_PAD_PROBE_OK;
  }

  // Sends a picture on from inside the probe. The pad's lock is held by this thread, and the probe lets it pass.
  void push(GstPad* pad, GstBuffer* buffer) {
    pushing = true;
    if (!lastKey.has_value() || timeOf(GST_BUFFER_PTS(buffer)) - *lastKey >= kKeyEvery) {
      gstreamer().gst_pad_send_event(
          pad,
          gstVideo().gst_video_event_new_downstream_force_key_unit(
              GST_BUFFER_PTS(buffer), GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE, FALSE, 0
          )
      );
      lastKey = timeOf(GST_BUFFER_PTS(buffer));
    }
    flow = gstreamer().gst_pad_chain(pad, buffer);
    pushing = false;
  }

  // Only changes on screen bring a picture. So the newest one that a pause left out is shown from the resume on, and
  // the last one is repeated at the end, which gives the video its full length.
  GstPadProbeReturn video(GstPad* pad, GstPadProbeInfo* info) {
    if (pushing) {
      return GST_PAD_PROBE_OK;
    }
    const bool atEnd = (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) != 0U;
    if (atEnd && GST_EVENT_TYPE(GST_PAD_PROBE_INFO_EVENT(info)) != GST_EVENT_EOS) {
      return GST_PAD_PROBE_OK;
    }
    GstBuffer* buffer = atEnd ? nullptr : GST_PAD_PROBE_INFO_BUFFER(info);
    const Time captured = atEnd ? running(now()) : timeOf(GST_BUFFER_PTS(buffer));

    std::optional<Time> at;
    std::optional<Time> resumed;
    Time length{};
    {
      const std::scoped_lock lock(mutex);
      if (atEnd && !timeline.has_value()) {
        return GST_PAD_PROBE_OK;
      }
      if (!timeline.has_value()) {
        timeline.emplace(captured);
        const GstClockTime base = gstreamer().gst_element_get_base_time(pipeline);
        begun = captured + timeOf(base);
        post(kStarted);
      }
      at = atEnd ? std::nullopt : timeline->place(captured);
      if (leftOut && !timeline->paused() && lastResume.has_value()) {
        resumed = timeline->place(*lastResume);
      }
      if (atEnd && !ended.has_value()) {
        // Nobody asked for the end: the screen is gone.
        post(kSourceEnded);
      }
      length = timeline->length(ended.value_or(captured));
    }

    if (leftOut && resumed.has_value() && (atEnd || (at.has_value() && *at > *resumed))) {
      last = std::move(leftOut);
      leftOut = BufferRef();
      show(pad, *resumed);
    }
    if (atEnd) {
      // As long as one picture at 60 a second.
      constexpr Time kFrame = 16'666'667ns;
      if (last && length - kFrame > lastAt) {
        show(pad, length - kFrame, kFrame);
      }
      last = BufferRef();
      leftOut = BufferRef();
      return GST_PAD_PROBE_OK;
    }
    if (!at.has_value()) {
      leftOut = BufferRef(buffer);
      return GST_PAD_PROBE_DROP;
    }
    leftOut = BufferRef();
    last = BufferRef(buffer);
    show(pad, *at);
    if (flow != GST_FLOW_OK) {
      GST_PAD_PROBE_INFO_FLOW_RETURN(info) = flow;
    }
    return GST_PAD_PROBE_DROP;
  }

  void postStructure(GstStructure* structure) const {
    gstreamer().gst_element_post_message(pipeline, gstreamer().gst_message_new_application(nullptr, structure));
  }

  void post(const char* what) const { postStructure(gstreamer().gst_structure_new_empty(what)); }

  void show(GstPad* pad, Time at, std::optional<Time> duration = std::nullopt) {
    // Two pictures at the same moment would confuse the encoder.
    at = std::max(at, lastAt + 1ms);
    lastAt = at;
    push(pad, placed(gstreamer().gst_buffer_ref(last.get()), at, duration));
  }

  GstPadProbeReturn sound(GstPad* pad, GstPadProbeInfo* info) {
    if (pushingSound) {
      return GST_PAD_PROBE_OK;
    }
    GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    constexpr gsize kFrameBytes = sizeof(float) * kChannels;
    const gsize frames = gstreamer().gst_buffer_get_size(buffer) / kFrameBytes;
    const Time from = timeOf(GST_BUFFER_PTS(buffer));
    const auto timeAt = [](gsize frame) { return Time(static_cast<std::int64_t>(frame * 1'000'000'000ULL / kRate)); };
    std::vector<recording::Timeline::Part> parts;
    {
      const std::scoped_lock lock(mutex);
      if (timeline.has_value()) {
        parts = timeline->cut(from, from + timeAt(frames));
      }
    }
    for (const auto& part : parts) {
      const auto frameAt = [&](Time time) {
        const double frame = static_cast<double>((time - from).count()) * kRate / 1e9;
        return std::min(static_cast<gsize>(std::llround(std::max(frame, 0.0))), frames);
      };
      const gsize first = frameAt(part.from);
      const gsize end = frameAt(part.to);
      if (end <= first) {
        continue;
      }
      GstBuffer* kept = gstreamer().gst_buffer_copy_region(
          buffer, static_cast<GstBufferCopyFlags>(GST_BUFFER_COPY_FLAGS | GST_BUFFER_COPY_MEMORY), first * kFrameBytes,
          (end - first) * kFrameBytes
      );
      pushingSound = true;
      const GstFlowReturn result = gstreamer().gst_pad_chain(pad, placed(kept, part.at, timeAt(end - first)));
      pushingSound = false;
      if (result != GST_FLOW_OK) {
        GST_PAD_PROBE_INFO_FLOW_RETURN(info) = result;
        break;
      }
    }
    return GST_PAD_PROBE_DROP;
  }

  // A video has one size: the one it began with. When the screen's changes, the picture is fitted into it with borders.
  static GstPadProbeReturn onSize(GstPad* /*pad*/, GstPadProbeInfo* info, gpointer self) {
    GstEvent* event = GST_PAD_PROBE_INFO_EVENT(info);
    auto* impl = static_cast<Impl*>(self);
    if (GST_EVENT_TYPE(event) != GST_EVENT_CAPS || std::exchange(impl->sized, true)) {
      return GST_PAD_PROBE_OK;
    }
    GstCaps* from = nullptr;
    gstreamer().gst_event_parse_caps(event, &from);
    const GstStructure* structure = gstreamer().gst_caps_get_structure(from, 0);
    int width = 0;
    int height = 0;
    if (gstreamer().gst_structure_get_int(structure, "width", &width)
        && gstreamer().gst_structure_get_int(structure, "height", &height)) {
      GstCaps* caps = nullptr;
      g_object_get(impl->size, "caps", &caps, nullptr);
      GstCaps* fixed = gstreamer().gst_caps_copy(caps);
      gstreamer().gst_caps_set_simple(
          fixed, "width", G_TYPE_INT, width, "height", G_TYPE_INT, height, "pixel-aspect-ratio",
          gstreamer().gst_fraction_get_type(), 1, 1, nullptr
      );
      g_object_set(impl->size, "caps", fixed, nullptr);
      gstreamer().gst_caps_unref(fixed);
      gstreamer().gst_caps_unref(caps);
    }
    return GST_PAD_PROBE_OK;
  }

  // Sets the crop in buffer pixels once the stream's size is known.
  static GstPadProbeReturn onCropCaps(GstPad* pad, GstPadProbeInfo* info, gpointer self) {
    GstEvent* event = GST_PAD_PROBE_INFO_EVENT(info);
    if (GST_EVENT_TYPE(event) != GST_EVENT_CAPS) {
      return GST_PAD_PROBE_OK;
    }
    const CropGeometry& geometry = *static_cast<const Impl*>(self)->setup.crop;
    GstCaps* caps = nullptr;
    gstreamer().gst_event_parse_caps(event, &caps);
    int width = 0;
    int height = 0;
    const GstStructure* structure = gstreamer().gst_caps_get_structure(caps, 0);
    if (!gstreamer().gst_structure_get_int(structure, "width", &width)
        || !gstreamer().gst_structure_get_int(structure, "height", &height)
        || geometry.stream.width <= 0
        || geometry.stream.height <= 0) {
      return GST_PAD_PROBE_OK;
    }
    // Logical to buffer pixels, rounded to even: NV12 chroma is subsampled 2x2.
    const double sx = static_cast<double>(width) / geometry.stream.width;
    const double sy = static_cast<double>(height) / geometry.stream.height;
    const auto even = [](double value) { return static_cast<int>(std::lround(value / 2.0)) * 2; };
    const LogicalRect& r = geometry.region;
    const int left = std::clamp(even(r.x * sx), 0, width - 2);
    const int top = std::clamp(even(r.y * sy), 0, height - 2);
    const int right = std::clamp(width - even((r.x + r.width) * sx), 0, width - left - 2);
    const int bottom = std::clamp(height - even((r.y + r.height) * sy), 0, height - top - 2);
    GstElement* crop = gstreamer().gst_pad_get_parent_element(pad);
    g_object_set(crop, "left", left, "top", top, "right", right, "bottom", bottom, nullptr);
    gstreamer().gst_object_unref(crop);
    return GST_PAD_PROBE_OK;
  }

  // ---- messages --------------------------------------------------------------------------------------------------

  // The pipeline's own time for a time of an event.
  Time running(Time at) const { return at - timeOf(gstreamer().gst_element_get_base_time(pipeline)); }

  Time now() const { return timeOf(gstreamer().gst_clock_get_time(clock)); }

  bool has(const SoundState& state, GstMessage* message) const {
    if (GST_MESSAGE_SRC(message) == nullptr) {
      return false;
    }
    return std::visit(
        [&](const auto& s) {
          if constexpr (requires { s.active; }) {
            return gstreamer().gst_object_has_as_ancestor(GST_MESSAGE_SRC(message), GST_OBJECT_CAST(s.active.bin))
                != FALSE;
          } else {
            return false;
          }
        },
        state
    );
  }

  GstElement* soundBinFor(GstMessage* message) const {
    if (GST_MESSAGE_SRC(message) == nullptr) {
      return nullptr;
    }
    for (const auto& [token, job] : soundJobs) {
      if (gstreamer().gst_object_has_as_ancestor(GST_MESSAGE_SRC(message), GST_OBJECT_CAST(job->bin))) {
        return job->bin;
      }
    }
    return nullptr;
  }

  bool isPictureSource(GstMessage* message) const {
    return std::ranges::any_of(pictureSources, [message](GstElement* source) {
      return GST_MESSAGE_SRC(message) == GST_OBJECT_CAST(source);
    });
  }
  bool hasBegun() {
    const std::scoped_lock lock(mutex);
    return timeline.has_value();
  }

  void error(GstMessage* message) {
    GError* err = nullptr;
    gstreamer().gst_message_parse_error(message, &err, nullptr);
    const std::string reason = err != nullptr ? err->message : "pipeline error";
    g_clear_error(&err);
    GstElement* soundBin = soundBinFor(message);
    if (has(microphone, message)) {
      transitionSound(microphone, SoundErrored{.bin = soundBin, .reason = reason}, true);
    } else if (has(computer, message)) {
      transitionSound(computer, SoundErrored{.bin = soundBin, .reason = reason}, false);
    } else if (soundBin != nullptr) {
      // Late error of a sound source that was already switched off.
    } else if (isPictureSource(message) && hasBegun()) {
      // The end of the pictures follows.
      kLog.warn("the screen's pictures ended: {}", reason);
    } else if (gstreamer().gst_object_has_as_ancestor(GST_MESSAGE_SRC(message), GST_OBJECT_CAST(pipeline)) && !over) {
      over = true;
      const std::scoped_lock lock(mutex);
      const bool plays =
          timeline.has_value() && timeline->length(running(now())) > std::chrono::milliseconds(2 * kPartMs);
      pending.push_back(
          recording::PipelineBroke{.id = setup.id, .file = setup.file, .reason = reason, .plays = plays, .at = now()}
      );
    }
  }

  void onStartDone(bool ok) {
    pipelinePhase = ok ? PipelinePhase::Running : PipelinePhase::Failed;
    if (ok) {
      if (endRequested && !over && !tearingDown.load()) {
        launchEndThread();
      }
      return;
    }
    if (!over) {
      over = true;
      pending.push_back(
          recording::PipelineBroke{
              .id = setup.id, .file = setup.file, .reason = "the encoder did not start", .plays = false, .at = now()
          }
      );
    }
  }

  void onApplication(const GstStructure* structure) {
    if (gstreamer().gst_structure_has_name(structure, kStarted)) {
      Time at{};
      {
        const std::scoped_lock lock(mutex);
        at = begun;
      }
      pending.push_back(recording::Started{.id = setup.id, .at = at});
    } else if (gstreamer().gst_structure_has_name(structure, kSourceEnded)) {
      pending.push_back(recording::SourceGone{.id = setup.id, .ending = setup.sourceGone, .at = now()});
    } else if (gstreamer().gst_structure_has_name(structure, kStartDone)) {
      gboolean ok = FALSE;
      gstreamer().gst_structure_get_boolean(structure, "ok", &ok);
      onStartDone(ok != FALSE);
    } else if (gstreamer().gst_structure_has_name(structure, kSoundOpenDone)) {
      guint64 token = 0;
      gboolean isMicrophone = FALSE;
      gboolean ok = FALSE;
      gstreamer().gst_structure_get_uint64(structure, "token", &token);
      gstreamer().gst_structure_get_boolean(structure, "microphone", &isMicrophone);
      gstreamer().gst_structure_get_boolean(structure, "ok", &ok);
      transitionSound(
          isMicrophone != FALSE ? microphone : computer,
          SoundOpened{.token = static_cast<std::uint64_t>(token), .ok = ok != FALSE}, isMicrophone != FALSE
      );
    } else if (gstreamer().gst_structure_has_name(structure, kSoundJobDone)) {
      reapFinishedSoundJobs();
    }
  }

  void dispatch() {
    while (bus != nullptr) {
      GstMessage* message = gstreamer().gst_bus_pop(bus);
      if (message == nullptr) {
        return;
      }
      switch (GST_MESSAGE_TYPE(message)) {
      case GST_MESSAGE_APPLICATION:
        onApplication(gstreamer().gst_message_get_structure(message));
        break;
      case GST_MESSAGE_EOS:
        if (!over) {
          over = true;
          pending.push_back(recording::FileEnded{.id = setup.id, .file = setup.file, .at = now()});
        }
        break;
      case GST_MESSAGE_ERROR:
        error(message);
        break;
      case GST_MESSAGE_LATENCY:
        if (pipelinePhase == PipelinePhase::Running) {
          gstreamer().gst_bin_recalculate_latency(GST_BIN_CAST(pipeline));
        }
        break;
      default:
        break;
      }
      gstreamer().gst_message_unref(message);
    }
  }

  enum class PipelinePhase : std::uint8_t { Idle, Starting, Running, Failed };

  Setup setup;
  std::optional<recording::ElementMaker> make;
  GstElement* pipeline = nullptr;
  GstClock* clock = nullptr;
  GstBus* bus = nullptr;
  int busFd = -1;
  PipelinePhase pipelinePhase = PipelinePhase::Idle;
  std::vector<GstElement*> pictureSources;
  GstElement* size = nullptr; // lets only pictures of the video's size pass
  GstElement* silence = nullptr;
  GstElement* mixer = nullptr;
  SoundState microphone;
  SoundState computer;
  std::uint64_t nextSoundToken = 0;
  std::map<std::uint64_t, std::shared_ptr<SoundJob>> soundJobs;
  std::thread startThread;
  std::thread endThread;
  std::atomic<bool> tearingDown = false;
  bool ending = false;
  bool endRequested = false;
  std::vector<recording::Event> pending;
  bool over = false;
  std::atomic<std::uint64_t> dropped = 0;
  bool opus = false;

  std::mutex mutex; // guards what follows, up to `begun`
  std::optional<recording::Timeline> timeline;
  std::optional<Time> lastResume;
  std::optional<Time> ended;
  Time begun{};

  // The thread that delivers pictures.
  bool pushing = false;
  GstFlowReturn flow = GST_FLOW_OK;
  std::optional<Time> lastKey;
  Time lastAt = -1ms;
  bool sized = false;
  BufferRef last;
  BufferRef leftOut;
  // The mixer's thread.
  bool pushingSound = false;
};

RecordingPipeline::RecordingPipeline(Setup setup) : m_impl(std::make_shared<Impl>(std::move(setup))) {
  prepare(m_impl->setup.testParts);
}

namespace {

  // Two, because the test parts are other plugins.
  std::atomic<bool> gPrepared = false;
  std::atomic<bool> gTestPartsPrepared = false;

} // namespace

bool RecordingPipeline::prepared() { return gPrepared; }

void RecordingPipeline::prepare(bool testParts) {
  std::atomic<bool>& done = testParts ? gTestPartsPrepared : gPrepared;
  if (done) {
    return;
  }
  if (!gstreamer().gst_is_initialized()) {
    gstreamer().gst_init(nullptr, nullptr);
  }
  // A plugin's library is read when its first element is made, so this makes one of each that start() makes.
  GstElement* unused = gstreamer().gst_pipeline_new(nullptr);
  recording::ElementMaker make(unused);
  (void)addVideoEncoder(make, testParts);
  (void)Impl::addSoundEncoder(make);
  for (const char* name :
       {"pipewiresrc", "queue", "videocrop", "mp4mux", "filesink", "audiotestsrc", "audiomixer", "audioconvert",
        "audioresample"}) {
    make.add(name);
  }
  gstreamer().gst_object_unref(unused);
  done = true;
}

RecordingPipeline::~RecordingPipeline() { (void)drop(); }

std::string RecordingPipeline::start() { return m_dropped ? std::string{} : m_impl->start(); }

void RecordingPipeline::pause(Time at) {
  if (m_dropped) {
    return;
  }
  const std::scoped_lock lock(m_impl->mutex);
  if (m_impl->timeline.has_value()) {
    m_impl->timeline->pause(m_impl->running(at));
  }
}

void RecordingPipeline::resume(Time at) {
  if (m_dropped) {
    return;
  }
  const std::scoped_lock lock(m_impl->mutex);
  if (m_impl->timeline.has_value()) {
    m_impl->timeline->resume(m_impl->running(at));
    m_impl->lastResume = m_impl->running(at);
  }
}

void RecordingPipeline::setSound(const recording::Sound& sound) {
  if (m_dropped) {
    return;
  }
  m_impl->reapFinishedSoundJobs();
  m_impl->transitionSound(
      m_impl->microphone, sound.microphone ? Impl::SoundEvent(Impl::SoundWantOn{}) : Impl::SoundWantOff{}, true
  );
  m_impl->transitionSound(
      m_impl->computer, sound.computer ? Impl::SoundEvent(Impl::SoundWantOn{}) : Impl::SoundWantOff{}, false
  );
}

void RecordingPipeline::endFile(Time at) {
  if (m_dropped) {
    return;
  }
  m_impl->endFile(at);
}

std::future<void> RecordingPipeline::drop(std::function<void()> after) {
  std::promise<void> done;
  std::future<void> future = done.get_future();
  if (m_dropped) {
    if (after) {
      after();
    }
    done.set_value();
    return future;
  }
  m_dropped = true;
  m_impl->tearingDown.store(true);
  m_impl->transitionSound(m_impl->microphone, Impl::SoundWantOff{}, true);
  m_impl->transitionSound(m_impl->computer, Impl::SoundWantOff{}, false);
  auto finished = std::make_shared<std::promise<void>>(std::move(done));
  BlockingPool::instance().run([impl = m_impl, after = std::move(after), finished] {
    if (impl->startThread.joinable()) {
      impl->startThread.join();
    }
    if (impl->pipeline != nullptr) {
      // Sound bins have locked state, so this closes the file immediately even if a sound bin is stuck.
      gstreamer().gst_element_set_state(impl->pipeline, GST_STATE_NULL);
    }
    if (impl->endThread.joinable()) {
      impl->endThread.join();
    }
    for (auto& [token, job] : std::exchange(impl->soundJobs, {})) {
      job->retire();
      if (job->thread.joinable()) {
        job->thread.join();
      }
      gstreamer().gst_object_unref(job->bin);
    }
    if (impl->bus != nullptr) {
      gstreamer().gst_object_unref(impl->bus);
      impl->bus = nullptr;
    }
    if (impl->pipeline != nullptr) {
      gstreamer().gst_object_unref(impl->pipeline);
      impl->pipeline = nullptr;
    }
    if (impl->clock != nullptr) {
      gstreamer().gst_object_unref(impl->clock);
      impl->clock = nullptr;
    }
    if (after) {
      after();
    }
    finished->set_value();
  });
  return future;
}

int RecordingPipeline::pollFd() const { return m_dropped ? -1 : m_impl->busFd; }

std::vector<recording::Event> RecordingPipeline::dispatch() {
  if (m_dropped) {
    return {};
  }
  m_impl->dispatch();
  return std::exchange(m_impl->pending, {});
}

const std::string& RecordingPipeline::file() const { return m_impl->setup.file; }

std::uint64_t RecordingPipeline::droppedPictures() const { return m_impl->dropped; }

bool RecordingPipeline::opusSound() const { return m_impl->opus; }
