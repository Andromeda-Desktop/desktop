#include "capture/recording_export.h"

#include "capture/gif_writer.h"
#include "capture/gstreamer_api.h"
#include "capture/recording_elements.h"
#include "core/log.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

using recording::ElementMaker;
using recording::Time;
using namespace std::chrono_literals;

namespace {

  constexpr Logger kLog("recording");

  constexpr const char* kStreams = "andromeda-export-streams";

} // namespace

struct RecordingExport::Impl {
  explicit Impl(Setup s) : setup(std::move(s)) {}

  std::string start() {
    std::error_code ec;
    if (std::filesystem::equivalent(setup.from, setup.to, ec)) {
      return "the recording cannot be replaced by a part of it";
    }
    pipeline = gstreamer().gst_pipeline_new("recording-export");
    make.emplace(pipeline);
    bus = gstreamer().gst_element_get_bus(pipeline);

    GstElement* file = make->add("filesrc");
    demux = make->add("qtdemux");
    // Its pictures and sound are linked as soon as it knows them.
    if (!ElementMaker::link({file, demux})) {
      return fail("the recording cannot be read");
    }
    g_object_set(file, "location", setup.from.c_str(), nullptr);
    const bool built = setup.format == recording::ExportFormat::Video ? buildVideo() : buildGif();
    if (!built) {
      return fail("nothing here can write this format");
    }
    g_signal_connect(demux, "pad-added", G_CALLBACK(onPad), this);
    g_signal_connect(demux, "no-more-pads", G_CALLBACK(onAllPads), this);

    GPollFD poll{};
    gstreamer().gst_bus_get_pollfd(bus, &poll);
    busFd = poll.fd;
    if (gstreamer().gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
      return fail("the file cannot be written");
    }
    return {};
  }

  std::string fail(const std::string& why) {
    tearDown();
    return make->missing().empty() ? why : "missing GStreamer element " + make->missing();
  }

  void tearDown() {
    if (pipeline == nullptr) {
      return;
    }
    gstreamer().gst_element_set_state(pipeline, GST_STATE_NULL);
    gstreamer().gst_object_unref(bus);
    gstreamer().gst_object_unref(pipeline);
    pipeline = nullptr;
    bus = nullptr;
    busFd = -1;
  }

  // From compressed to raw pictures.
  std::vector<GstElement*> decoder() {
    GstElement* element = setup.software ? make->first({"openh264dec", "avdec_h264"})
                                         : make->first({"vah264dec", "nvh264dec", "openh264dec", "avdec_h264"});
    if (element != nullptr) {
      GstPad* pad = gstreamer().gst_element_get_static_pad(element, "src");
      gstreamer().gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, onDecoded, nullptr, nullptr);
      gstreamer().gst_object_unref(pad);
    }
    videoIn = make->add("queue");
    return {videoIn, make->add("h264parse"), element};
  }

  // openh264dec does not say that black is 16 and white 235, as in any video, and everything would look washed out.
  static GstPadProbeReturn onDecoded(GstPad* /*pad*/, GstPadProbeInfo* info, gpointer /*self*/) {
    GstEvent* event = GST_PAD_PROBE_INFO_EVENT(info);
    if (GST_EVENT_TYPE(event) != GST_EVENT_CAPS) {
      return GST_PAD_PROBE_OK;
    }
    GstCaps* caps = nullptr;
    gstreamer().gst_event_parse_caps(event, &caps);
    // range:matrix:transfer:primaries, or the name of a usual set of them.
    const char* colors =
        gstreamer().gst_structure_get_string(gstreamer().gst_caps_get_structure(caps, 0), "colorimetry");
    if (colors == nullptr || !std::string_view(colors).starts_with("0:")) {
      return GST_PAD_PROBE_OK;
    }
    const std::string known = std::string("2") + (colors + 1);
    GstCaps* told = gstreamer().gst_caps_copy(caps);
    gstreamer().gst_caps_set_simple(told, "colorimetry", G_TYPE_STRING, known.c_str(), nullptr);
    GST_PAD_PROBE_INFO_DATA(info) = gstreamer().gst_event_new_caps(told);
    gstreamer().gst_caps_unref(told);
    gstreamer().gst_mini_object_unref(reinterpret_cast<GstMiniObject*>(event));
    return GST_PAD_PROBE_OK;
  }

  bool buildVideo() {
    recording::VideoEncoder encoder = addVideoEncoder(*make, setup.software);
    GstElement* mux = make->add("mp4mux");
    GstElement* sink = make->add("filesink");
    if (encoder.chain.empty() || mux == nullptr || sink == nullptr) {
      return false;
    }
    g_object_set(sink, "location", setup.to.c_str(), "sync", FALSE, "async", FALSE, nullptr);
    std::vector<GstElement*> video = decoder();
    video.append_range(encoder.chain);
    video.insert(video.end(), {make->add("queue"), mux, sink});
    // Sound is taken over as it is: every packet of it stands alone and lasts about 20 ms.
    muxer = mux;
    return ElementMaker::link(video);
  }

  bool buildGif() {
    GstElement* sink = make->add("appsink");
    if (sink == nullptr) {
      return false;
    }
    GstCaps* caps = gstreamer().gst_caps_new_simple(
        "video/x-raw", "format", G_TYPE_STRING, "RGBA", "colorimetry", G_TYPE_STRING, "sRGB", "width",
        gstreamer().gst_int_range_get_type(), 1, setup.gifMaxSize, "height", gstreamer().gst_int_range_get_type(), 1,
        setup.gifMaxSize, "pixel-aspect-ratio", gstreamer().gst_fraction_get_type(), 1, 1, nullptr
    );
    g_object_set(sink, "caps", caps, "sync", FALSE, "max-buffers", 2U, nullptr);
    gstreamer().gst_caps_unref(caps);
    GstAppSinkCallbacks callbacks{};
    callbacks.new_sample = [](GstAppSink* from, gpointer self) { return static_cast<Impl*>(self)->picture(from); };
    gstApp().gst_app_sink_set_callbacks(reinterpret_cast<GstAppSink*>(sink), &callbacks, this, nullptr);
    gif.open(setup.to, std::ios::binary | std::ios::trunc);
    std::vector<GstElement*> video = decoder();
    video.insert(video.end(), {make->add("videoconvertscale"), sink});
    return gif.is_open() && ElementMaker::link(video);
  }

  // ---- the thread that reads ---------------------------------------------------------------------------------------

  static void onPad(GstElement* /*demux*/, GstPad* pad, gpointer self) { static_cast<Impl*>(self)->linkPad(pad); }

  void linkPad(GstPad* pad) {
    GstCaps* caps = gstreamer().gst_pad_get_current_caps(pad);
    const std::string_view type = caps != nullptr
        ? gstreamer().gst_structure_get_name(gstreamer().gst_caps_get_structure(caps, 0))
        : std::string_view();
    if (type.starts_with("video/") && !videoLinked) {
      videoLinked = connect(pad, videoIn);
    } else if (type.starts_with("audio/") && muxer != nullptr && !audioLinked) {
      GstElement* queue = make->add("queue");
      audioLinked = ElementMaker::link({queue, muxer})
          && gstreamer().gst_element_sync_state_with_parent(queue)
          && connect(pad, queue);
      gstreamer().gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, onSound, this, nullptr);
    }
    if (caps != nullptr) {
      gstreamer().gst_caps_unref(caps);
    }
  }

  // Nothing flows until the main thread has asked for the part.
  bool connect(GstPad* pad, GstElement* to) {
    GstPad* sink = gstreamer().gst_element_get_static_pad(to, "sink");
    const bool linked = gstreamer().gst_pad_link(pad, sink) == GST_PAD_LINK_OK;
    gstreamer().gst_object_unref(sink);
    const gulong probe = gstreamer().gst_pad_add_probe(
        pad, GST_PAD_PROBE_TYPE_BLOCK_DOWNSTREAM, [](GstPad*, GstPadProbeInfo*, gpointer) { return GST_PAD_PROBE_OK; },
        nullptr, nullptr
    );
    held.emplace_back(pad, probe);
    return linked;
  }

  static void onAllPads(GstElement* /*demux*/, gpointer self) {
    GstElement* pipeline = static_cast<Impl*>(self)->pipeline;
    gstreamer().gst_element_post_message(
        pipeline, gstreamer().gst_message_new_application(nullptr, gstreamer().gst_structure_new_empty(kStreams))
    );
  }

  // Reading starts at a picture that stands alone. Decoders leave out what comes before the part, and packets of sound
  // need this.
  static GstPadProbeReturn onSound(GstPad* /*pad*/, GstPadProbeInfo* info, gpointer self) {
    const auto from = static_cast<GstClockTime>(static_cast<Impl*>(self)->setup.range.from.count());
    const GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    return GST_BUFFER_PTS_IS_VALID(buffer) && GST_BUFFER_PTS(buffer) < from ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
  }

  // At most gifMaxRate pictures a second. One that comes too early waits for its turn, and a newer one replaces it, so
  // the last change before the screen stands still is always shown.
  bool add(Time at) {
    const Time next = shownAt.has_value() ? *shownAt + Time(1s) / setup.gifMaxRate : Time::zero();
    bool ok = true;
    if (!waiting.empty() && at > next) {
      ok = writer->add(waiting, next);
      waiting.clear();
      shownAt = next;
      return ok && add(at);
    }
    if (at < next) {
      waiting = pixels;
      return ok;
    }
    shownAt = at;
    return writer->add(pixels, at);
  }
  bool finishGif() {
    const Time end = setup.range.to - setup.range.from;
    if (writer.has_value() && !waiting.empty()) {
      const Time next = *shownAt + Time(1s) / setup.gifMaxRate;
      if (next < end && !writer->add(waiting, next)) {
        return false;
      }
    }
    return writer.has_value() && writer->finish(end);
  }

  GstFlowReturn picture(GstAppSink* sink) {
    GstSample* sample = gstApp().gst_app_sink_try_pull_sample(sink, 0);
    if (sample == nullptr) {
      return GST_FLOW_OK;
    }
    bool ok = false;
    GstVideoInfo info;
    GstVideoFrame frame;
    GstBuffer* buffer = gstreamer().gst_sample_get_buffer(sample);
    if (gstVideo().gst_video_info_from_caps(&info, gstreamer().gst_sample_get_caps(sample))
        && gstVideo().gst_video_frame_map(&frame, &info, buffer, GST_MAP_READ)) {
      const int width = GST_VIDEO_FRAME_WIDTH(&frame);
      const int height = GST_VIDEO_FRAME_HEIGHT(&frame);
      const std::size_t row = static_cast<std::size_t>(width) * 4;
      pixels.resize(row * static_cast<std::size_t>(height));
      for (int y = 0; y < height; ++y) {
        const auto* from = static_cast<const std::uint8_t*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0))
            + static_cast<std::ptrdiff_t>(y) * GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
        std::copy_n(from, row, pixels.begin() + static_cast<std::ptrdiff_t>(row) * y);
      }
      gstVideo().gst_video_frame_unmap(&frame);
      if (!writer.has_value()) {
        writer.emplace(width, height, [this](std::span<const std::uint8_t> bytes) {
          gif.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
          return gif.good();
        });
      }
      ok = add(std::chrono::nanoseconds(GST_BUFFER_PTS(buffer)) - setup.range.from);
    }
    gstreamer().gst_sample_unref(sample);
    return ok ? GST_FLOW_OK : GST_FLOW_ERROR;
  }

  // ---- messages ----------------------------------------------------------------------------------------------------

  void seek() {
    if (!videoLinked) {
      failed("there are no pictures in it");
      return;
    }
    const bool found = gstreamer().gst_element_send_event(
        demux,
        gstreamer().gst_event_new_seek(
            1.0, GST_FORMAT_TIME, static_cast<GstSeekFlags>(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
            GST_SEEK_TYPE_SET, setup.range.from.count(), GST_SEEK_TYPE_SET, setup.range.to.count()
        )
    );
    for (const auto& [pad, probe] : std::exchange(held, {})) {
      gstreamer().gst_pad_remove_probe(pad, probe);
    }
    if (!found) {
      failed("the part cannot be found in it");
    }
  }

  void failed(const std::string& reason) {
    if (!std::exchange(over, true)) {
      pending.push_back(recording::ExportFailed{.id = setup.id, .reason = reason});
    }
  }

  void done() {
    if (setup.format == recording::ExportFormat::Gif) {
      // The reading thread is through.
      const bool whole = finishGif();
      gif.close();
      if (!whole || gif.fail()) {
        failed("the file cannot be written");
        return;
      }
    }
    if (!std::exchange(over, true)) {
      pending.push_back(recording::ExportDone{.id = setup.id, .file = setup.to});
    }
  }

  void dispatch() {
    while (bus != nullptr) {
      GstMessage* message = gstreamer().gst_bus_pop(bus);
      if (message == nullptr) {
        return;
      }
      if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_APPLICATION) {
        seek();
      } else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS) {
        done();
      } else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
        GError* error = nullptr;
        gstreamer().gst_message_parse_error(message, &error, nullptr);
        const std::string reason = error != nullptr ? error->message : "pipeline error";
        g_clear_error(&error);
        kLog.warn("saving a part of {} failed: {}", setup.from, reason);
        failed(reason);
      }
      gstreamer().gst_message_unref(message);
    }
  }

  Setup setup;
  GstElement* pipeline = nullptr;
  std::optional<ElementMaker> make;
  GstBus* bus = nullptr;
  int busFd = -1;
  GstElement* demux = nullptr;
  GstElement* videoIn = nullptr;
  GstElement* muxer = nullptr; // takes the sound; a GIF has none
  std::vector<recording::Event> pending;
  bool over = false;

  // The reading thread, up to the message that everything is linked; the main thread after it.
  bool videoLinked = false;
  bool audioLinked = false;
  std::vector<std::pair<GstPad*, gulong>> held;

  // The thread that delivers pictures, up to the end of them; the main thread after it.
  std::ofstream gif;
  std::optional<GifWriter> writer;
  std::vector<std::uint8_t> pixels;
  std::vector<std::uint8_t> waiting; // too early to be shown
  std::optional<Time> shownAt;
};

RecordingExport::RecordingExport(Setup setup) : m_impl(std::make_unique<Impl>(std::move(setup))) {
  if (!gstreamer().gst_is_initialized()) {
    gstreamer().gst_init(nullptr, nullptr);
  }
}

RecordingExport::~RecordingExport() { m_impl->tearDown(); }

std::string RecordingExport::start() { return m_impl->start(); }

int RecordingExport::pollFd() const { return m_impl->busFd; }

std::vector<recording::Event> RecordingExport::dispatch() {
  m_impl->dispatch();
  return std::exchange(m_impl->pending, {});
}

const std::string& RecordingExport::file() const { return m_impl->setup.to; }
