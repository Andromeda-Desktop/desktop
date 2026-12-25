#include "capture/recording_pipeline.h"

#include "capture/gstreamer_api.h"
#include "capture/recording_parts.h"
#include "capture/recording_timeline.h"
#include "core/log.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>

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

struct RecordingPipeline::Impl {
  explicit Impl(Setup s) : setup(std::move(s)) {}

  // ---- building --------------------------------------------------------------------------------------------------

  // nullptr when it is not installed.
  GstElement* optional(const char* factory) {
    GstElement* element = gstreamer().gst_element_factory_make(factory, nullptr);
    if (element != nullptr) {
      gstreamer().gst_bin_add(GST_BIN_CAST(pipeline), element);
    }
    return element;
  }

  GstElement* add(const char* factory, GstElement* bin = nullptr) {
    GstElement* element = gstreamer().gst_element_factory_make(factory, nullptr);
    if (element == nullptr) {
      if (missing.empty()) {
        missing = factory;
      }
      return nullptr;
    }
    gstreamer().gst_bin_add(GST_BIN_CAST(bin != nullptr ? bin : pipeline), element);
    return element;
  }

  GstElement* addCaps(GstCaps* caps, GstElement* bin = nullptr) {
    GstElement* filter = add("capsfilter", bin);
    if (filter != nullptr) {
      g_object_set(filter, "caps", caps, nullptr);
    }
    gstreamer().gst_caps_unref(caps);
    return filter;
  }

  static bool link(const std::vector<GstElement*>& chain) {
    for (std::size_t i = 1; i < chain.size(); ++i) {
      if (chain[i - 1] == nullptr || chain[i] == nullptr || !gstreamer().gst_element_link(chain[i - 1], chain[i])) {
        return false;
      }
    }
    return true;
  }

  static GstCaps* nv12(const char* feature) {
    GstCaps* caps = gstreamer().gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", nullptr);
    if (feature != nullptr) {
      gstreamer().gst_caps_set_features(caps, 0, gstreamer().gst_caps_features_new_single_static_str(feature));
    }
    return caps;
  }

  static GstCaps* samples() {
    return gstreamer().gst_caps_new_simple(
        "audio/x-raw", "format", G_TYPE_STRING, "F32LE", "layout", G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT,
        kRate, "channels", G_TYPE_INT, kChannels, nullptr
    );
  }

  std::string fail(const std::string& why) {
    tearDown();
    return missing.empty() ? why : "missing GStreamer element " + missing;
  }

  std::string start() {
    pipeline = gstreamer().gst_pipeline_new("recorder");
    // The clock that events are given in, whatever the sources would rather use.
    clock = gstreamer().gst_system_clock_obtain();
    gstreamer().gst_pipeline_use_clock(GST_PIPELINE_CAST(pipeline), clock);

    std::vector<GstElement*> video = setup.source([this](const char* factory) { return add(factory); });
    pictureSources = video;
    GstElement* waiting = add("queue");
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

    // Graphics cards first. The last one encodes on the processor, for machines where no card can.
    GstElement* encoder = nullptr;
    std::string_view encoderName;
    for (const char* factory : {"vah264enc", "vah264lpenc", "nvh264enc", "x264enc"}) {
      if (!setup.testParts || std::string_view(factory) == "x264enc") {
        encoder = optional(factory);
      }
      if (encoder != nullptr) {
        encoderName = factory;
        break;
      }
    }
    if (encoder == nullptr) {
      return fail("nothing here can encode H.264 video");
    }
    kLog.info("encoding with {}", encoderName);
    const bool va = encoderName.starts_with("va");
    if (encoderName == "x264enc") {
      gstreamer().gst_util_set_object_arg(G_OBJECT(encoder), "tune", "zerolatency");
      gstreamer().gst_util_set_object_arg(G_OBJECT(encoder), "speed-preset", "ultrafast");
      gstreamer().gst_util_set_object_arg(G_OBJECT(encoder), "pass", "qual");
    }
    const char* convert = va ? "vapostproc" : "videoconvertscale";
    GstElement* crop = nullptr;
    if (setup.crop.has_value()) {
      // A region is cut out of a system-memory copy: vapostproc ignores crop metadata on VA surfaces.
      crop = add("videocrop");
      video.insert(video.end(), {add(convert), addCaps(nv12(nullptr)), crop});
    }
    GstElement* mux = add("mp4mux");
    GstElement* sink = add("filesink");
    if (mux == nullptr || sink == nullptr) {
      return fail("");
    }
    g_object_set(mux, "fragment-duration", kPartMs, nullptr);
    gstreamer().gst_util_set_object_arg(G_OBJECT(mux), "fragment-mode", "first-moov-then-finalise");
    // Straight to the file: a video of a still screen is so small that seconds of it would wait in a buffer.
    gstreamer().gst_util_set_object_arg(G_OBJECT(sink), "buffer-mode", "unbuffered");
    g_object_set(sink, "location", setup.file.c_str(), "sync", FALSE, "async", FALSE, nullptr);
    GstElement* fit = add(convert);
    size = addCaps(nv12(va ? "memory:VAMemory" : nullptr));
    if (fit != nullptr) {
      g_object_set(fit, "add-borders", TRUE, nullptr);
      probe(fit, "sink", GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, onSize);
    }
    video.insert(video.end(), {fit, size, encoder, add("h264parse"), add("queue"), mux, sink});
    if (!link(video)) {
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
    if (gstreamer().gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
      return fail("the encoder did not start");
    }
    return {};
  }

  // One sound track for the whole video: silence that never ends, with the microphone and the computer's sound mixed
  // in while they are on. Without an encoder for it the video has no sound.
  bool buildSound(GstElement* mux) {
    GstElement* encoder = nullptr;
    // AAC plays everywhere but its encoder is in gst-plugins-bad; Opus is in gst-plugins-base.
    for (const char* factory : {"fdkaacenc", "opusenc"}) {
      encoder = optional(factory);
      if (encoder != nullptr) {
        opus = std::string_view(factory) == "opusenc";
        break;
      }
    }
    if (encoder == nullptr) {
      kLog.warn("no encoder for sound: the video is silent");
      return true;
    }
    GstElement* silence = add("audiotestsrc");
    mixer = add("audiomixer");
    if (silence == nullptr || mixer == nullptr) {
      return false;
    }
    gstreamer().gst_util_set_object_arg(G_OBJECT(silence), "wave", "silence");
    g_object_set(silence, "is-live", TRUE, "samplesperbuffer", kRate / 100, nullptr);
    g_object_set(mixer, "latency", kSoundLatency, "min-upstream-latency", kSoundLatency, nullptr);
    GstElement* mixed = add("queue");
    if (!link(
            {silence, addCaps(samples()), mixer, addCaps(samples()), mixed, add("audioconvert"), add("audioresample"),
             encoder, add("queue"), mux}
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

  void tearDown() {
    if (pipeline == nullptr) {
      return;
    }
    gstreamer().gst_element_set_state(pipeline, GST_STATE_NULL);
    if (bus != nullptr) {
      gstreamer().gst_object_unref(bus);
      bus = nullptr;
    }
    gstreamer().gst_object_unref(pipeline);
    pipeline = nullptr;
    gstreamer().gst_object_unref(clock);
    clock = nullptr;
    busFd = -1;
    microphone = {};
    computer = {};
  }

  // ---- sound sources ---------------------------------------------------------------------------------------------

  struct SoundSource {
    GstElement* bin = nullptr;
    GstPad* mixerPad = nullptr;
  };

  void open(SoundSource& source, bool isMicrophone) {
    if (mixer == nullptr || pipeline == nullptr || source.bin != nullptr) {
      return;
    }
    GstElement* bin = gstreamer().gst_bin_new(nullptr);
    gstreamer().gst_bin_add(GST_BIN_CAST(pipeline), bin);
    GstElement* from = add(setup.testParts ? "audiotestsrc" : "pipewiresrc", bin);
    if (from != nullptr && setup.testParts) {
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
    GstElement* outlet = addCaps(samples(), bin);
    const bool linked = link({from, add("queue", bin), add("audioconvert", bin), add("audioresample", bin), outlet});
    source.bin = bin;
    if (!linked) {
      lost(source, isMicrophone, "missing GStreamer element " + missing);
      return;
    }
    GstPad* inner = gstreamer().gst_element_get_static_pad(outlet, "src");
    GstPad* outer = gstreamer().gst_ghost_pad_new("src", inner);
    gstreamer().gst_object_unref(inner);
    gstreamer().gst_element_add_pad(bin, outer);
    source.mixerPad = gstreamer().gst_element_request_pad_simple(mixer, "sink_%u");
    if (source.mixerPad == nullptr
        || gstreamer().gst_pad_link(outer, source.mixerPad) != GST_PAD_LINK_OK
        || !gstreamer().gst_element_sync_state_with_parent(bin)) {
      lost(source, isMicrophone, "it cannot be opened");
    }
  }

  void close(SoundSource& source) {
    if (source.bin == nullptr) {
      return;
    }
    // Releasing the pad wakes a source that waits for the mixer, so the source can stop.
    if (source.mixerPad != nullptr) {
      gstreamer().gst_element_release_request_pad(mixer, source.mixerPad);
      gstreamer().gst_object_unref(source.mixerPad);
    }
    gstreamer().gst_element_set_state(source.bin, GST_STATE_NULL);
    gstreamer().gst_bin_remove(GST_BIN_CAST(pipeline), source.bin);
    source = {};
  }

  void lost(SoundSource& source, bool isMicrophone, const std::string& reason) {
    close(source);
    pending.push_back(
        recording::SoundLost{
            .id = setup.id, .sound = {.microphone = isMicrophone, .computer = !isMicrophone}, .reason = reason
        }
    );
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

  void post(const char* what) const {
    gstreamer().gst_element_post_message(
        pipeline, gstreamer().gst_message_new_application(nullptr, gstreamer().gst_structure_new_empty(what))
    );
  }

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

  bool has(const SoundSource& source, GstMessage* message) const {
    return source.bin != nullptr
        && gstreamer().gst_object_has_as_ancestor(GST_MESSAGE_SRC(message), GST_OBJECT_CAST(source.bin));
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
    GError* error = nullptr;
    gstreamer().gst_message_parse_error(message, &error, nullptr);
    const std::string reason = error != nullptr ? error->message : "pipeline error";
    g_clear_error(&error);
    if (has(microphone, message)) {
      lost(microphone, true, reason);
    } else if (has(computer, message)) {
      lost(computer, false, reason);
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
    // Anything else is the last word of a sound source that was just closed.
  }

  void dispatch() {
    while (bus != nullptr) {
      GstMessage* message = gstreamer().gst_bus_pop(bus);
      if (message == nullptr) {
        return;
      }
      switch (GST_MESSAGE_TYPE(message)) {
      case GST_MESSAGE_APPLICATION:
        if (gstreamer().gst_structure_has_name(gstreamer().gst_message_get_structure(message), kStarted)) {
          pending.push_back(recording::Started{.id = setup.id, .at = begun});
        } else {
          pending.push_back(recording::SourceGone{.id = setup.id, .ending = setup.sourceGone, .at = now()});
        }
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
        gstreamer().gst_bin_recalculate_latency(GST_BIN_CAST(pipeline));
        break;
      default:
        break;
      }
      gstreamer().gst_message_unref(message);
    }
  }

  Setup setup;
  std::string missing;
  GstElement* pipeline = nullptr;
  GstClock* clock = nullptr;
  GstBus* bus = nullptr;
  int busFd = -1;
  std::vector<GstElement*> pictureSources;
  GstElement* size = nullptr; // lets only pictures of the video's size pass
  GstElement* mixer = nullptr;
  SoundSource microphone;
  SoundSource computer;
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

RecordingPipeline::RecordingPipeline(Setup setup) : m_impl(std::make_unique<Impl>(std::move(setup))) { prepare(); }

namespace {

  std::atomic<bool> gPrepared = false;

} // namespace

bool RecordingPipeline::prepared() { return gPrepared; }

void RecordingPipeline::prepare() {
  if (gPrepared) {
    return;
  }
  if (!gstreamer().gst_is_initialized()) {
    gstreamer().gst_init(nullptr, nullptr);
  }
  // A plugin's library is read when its first element is made.
  for (const char* name : {"pipewiresrc", "videoconvertscale", "videocrop", "vah264enc", "h264parse", "mp4mux"}) {
    if (GstElement* element = gstreamer().gst_element_factory_make(name, nullptr); element != nullptr) {
      gstreamer().gst_object_unref(element);
    }
  }
  gPrepared = true;
}

RecordingPipeline::~RecordingPipeline() { m_impl->tearDown(); }

std::string RecordingPipeline::start() { return m_impl->start(); }

void RecordingPipeline::pause(Time at) {
  const std::scoped_lock lock(m_impl->mutex);
  if (m_impl->timeline.has_value()) {
    m_impl->timeline->pause(m_impl->running(at));
  }
}

void RecordingPipeline::resume(Time at) {
  const std::scoped_lock lock(m_impl->mutex);
  if (m_impl->timeline.has_value()) {
    m_impl->timeline->resume(m_impl->running(at));
    m_impl->lastResume = m_impl->running(at);
  }
}

void RecordingPipeline::setSound(const recording::Sound& sound) {
  const auto apply = [&](Impl::SoundSource& source, bool on, bool isMicrophone) {
    if (on) {
      m_impl->open(source, isMicrophone);
    } else {
      m_impl->close(source);
    }
  };
  apply(m_impl->microphone, sound.microphone, true);
  apply(m_impl->computer, sound.computer, false);
}

void RecordingPipeline::endFile(Time at) {
  if (m_impl->pipeline == nullptr) {
    return;
  }
  {
    // What is captured until the end arrives does not count.
    const std::scoped_lock lock(m_impl->mutex);
    if (m_impl->timeline.has_value()) {
      const Time end = m_impl->running(at);
      m_impl->timeline->pause(end);
      m_impl->ended = end;
    }
  }
  gstreamer().gst_element_send_event(m_impl->pipeline, gstreamer().gst_event_new_eos());
}

int RecordingPipeline::pollFd() const { return m_impl->busFd; }

std::vector<recording::Event> RecordingPipeline::dispatch() {
  m_impl->dispatch();
  return std::exchange(m_impl->pending, {});
}

const std::string& RecordingPipeline::file() const { return m_impl->setup.file; }

std::uint64_t RecordingPipeline::droppedPictures() const { return m_impl->dropped; }

bool RecordingPipeline::opusSound() const { return m_impl->opus; }
