#include "capture/recording_strip.h"

#include "capture/gstreamer_api.h"
#include "capture/recording_elements.h"
#include "core/log.h"
#include "core/sys/sys.h"

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string_view>
#include <thread>
#include <utility>

using recording::ElementMaker;
using namespace std::chrono_literals;

namespace {

  constexpr Logger kLog("recording");

  // A picture that takes longer is left out.
  constexpr auto kPatience = 3s;
  // How often it looks whether the strip is still wanted: whoever closes it waits no longer than this.
  constexpr auto kStep = 20ms;
  // Recordings have a picture that stands alone this often. Where the pictures of the strip are further apart, the
  // nearest of those is close enough and much faster to read.
  constexpr std::chrono::nanoseconds kKeyEvery = 2s;

  void linkPictures(GstElement* /*demux*/, GstPad* pad, gpointer to) {
    GstCaps* caps = gstreamer().gst_pad_get_current_caps(pad);
    if (caps == nullptr) {
      return;
    }
    const std::string_view type = gstreamer().gst_structure_get_name(gstreamer().gst_caps_get_structure(caps, 0));
    if (type.starts_with("video/")) {
      GstPad* sink = gstreamer().gst_element_get_static_pad(static_cast<GstElement*>(to), "sink");
      if (!gstreamer().gst_pad_is_linked(sink)) {
        gstreamer().gst_pad_link(pad, sink);
      }
      gstreamer().gst_object_unref(sink);
    }
    gstreamer().gst_caps_unref(caps);
  }

  std::optional<RecordingStrip::Picture> pictureOf(GstSample* sample) {
    GstVideoInfo info;
    GstVideoFrame frame;
    if (!gstVideo().gst_video_info_from_caps(&info, gstreamer().gst_sample_get_caps(sample))
        || !gstVideo().gst_video_frame_map(&frame, &info, gstreamer().gst_sample_get_buffer(sample), GST_MAP_READ)) {
      return std::nullopt;
    }
    RecordingStrip::Picture picture;
    picture.width = GST_VIDEO_FRAME_WIDTH(&frame);
    picture.height = GST_VIDEO_FRAME_HEIGHT(&frame);
    const std::size_t row = static_cast<std::size_t>(picture.width) * 4;
    picture.rgba.reserve(row * static_cast<std::size_t>(picture.height));
    for (int y = 0; y < picture.height; ++y) {
      const auto* from = static_cast<const std::uint8_t*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0))
          + static_cast<std::ptrdiff_t>(y) * GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
      picture.rgba.insert(picture.rgba.end(), from, from + row);
    }
    gstVideo().gst_video_frame_unmap(&frame);
    return picture;
  }

} // namespace

struct RecordingStrip::Impl {
  Impl(std::string f, std::chrono::nanoseconds l, int c, int h) : file(std::move(f)), length(l), count(c), height(h) {}

  void read(const std::stop_token& stop) {
    GstElement* pipeline = gstreamer().gst_pipeline_new("recording-strip");
    ElementMaker make(pipeline);
    GstElement* source = make.add("filesrc");
    GstElement* demux = make.add("qtdemux");
    GstElement* first = nullptr;
    std::vector<GstElement*> chain = recording::addVideoDecoder(make, false, &first);
    GstElement* sink = make.add("appsink");
    chain.push_back(make.add("videoconvertscale"));
    chain.push_back(sink);
    if (sink != nullptr && source != nullptr) {
      GstCaps* caps = gstreamer().gst_caps_new_simple(
          "video/x-raw", "format", G_TYPE_STRING, "RGBA", "colorimetry", G_TYPE_STRING, "sRGB", "height", G_TYPE_INT,
          height, "pixel-aspect-ratio", gstreamer().gst_fraction_get_type(), 1, 1, nullptr
      );
      g_object_set(sink, "caps", caps, "max-buffers", 1U, nullptr);
      gstreamer().gst_caps_unref(caps);
      g_object_set(source, "location", file.c_str(), nullptr);
    }
    if (ElementMaker::link({source, demux}) && ElementMaker::link(chain)) {
      g_signal_connect(demux, "pad-added", G_CALLBACK(linkPictures), first);
      gstreamer().gst_element_set_state(pipeline, GST_STATE_PAUSED);
      GstStateChangeReturn state = GST_STATE_CHANGE_ASYNC;
      untilDone(stop, [&](GstClockTime step) {
        state = gstreamer().gst_element_get_state(pipeline, nullptr, nullptr, step);
        return state != GST_STATE_CHANGE_ASYNC;
      });
      if (state == GST_STATE_CHANGE_SUCCESS) {
        for (int i = 0; i < count && !stop.stop_requested(); ++i) {
          readOne(stop, pipeline, reinterpret_cast<GstAppSink*>(sink), i);
        }
      } else if (!stop.stop_requested()) {
        kLog.warn("no film strip: {} cannot be read", file);
      }
    } else {
      kLog.warn("no film strip: missing GStreamer element {}", make.missing());
    }
    gstreamer().gst_element_set_state(pipeline, GST_STATE_NULL);
    gstreamer().gst_object_unref(pipeline);
  }

  // Runs `done` with a short time to wait until it returns true, the patience ends or nobody wants the strip any more.
  template <class Done> static void untilDone(const std::stop_token& stop, Done done) {
    const auto end = std::chrono::steady_clock::now() + kPatience;
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < end) {
      if (done(static_cast<GstClockTime>(std::chrono::nanoseconds(kStep).count()))) {
        return;
      }
    }
  }

  void readOne(const std::stop_token& stop, GstElement* pipeline, GstAppSink* sink, int index) {
    const std::chrono::nanoseconds share = length / count;
    const int near = share > kKeyEvery ? GST_SEEK_FLAG_KEY_UNIT | GST_SEEK_FLAG_SNAP_NEAREST : GST_SEEK_FLAG_ACCURATE;
    if (!gstreamer().gst_element_seek_simple(
            pipeline, GST_FORMAT_TIME, static_cast<GstSeekFlags>(GST_SEEK_FLAG_FLUSH | near),
            (share * index + share / 2).count()
        )) {
      return;
    }
    GstSample* sample = nullptr;
    untilDone(stop, [&](GstClockTime step) {
      const auto asked = std::chrono::steady_clock::now();
      sample = gstApp().gst_app_sink_try_pull_preroll(sink, step);
      // It answers at once when nothing more can come.
      return sample != nullptr || std::chrono::steady_clock::now() - asked < kStep / 2;
    });
    if (sample == nullptr) {
      return;
    }
    std::optional<Picture> picture = pictureOf(sample);
    gstreamer().gst_sample_unref(sample);
    if (!picture.has_value()) {
      return;
    }
    picture->index = index;
    {
      const std::scoped_lock lock(mutex);
      pictures.push_back(std::move(*picture));
    }
    ready.signal();
  }

  const std::string file;
  const std::chrono::nanoseconds length;
  const int count;
  const int height;
  sys::WakeFd ready;
  std::mutex mutex;
  std::vector<Picture> pictures;
  std::jthread thread; // last: ends before what it uses
};

RecordingStrip::RecordingStrip(std::string file, std::chrono::nanoseconds length, int count, int height)
    : m_impl(std::make_unique<Impl>(std::move(file), length, std::max(1, count), std::max(1, height))) {
  if (!gstreamer().gst_is_initialized()) {
    gstreamer().gst_init(nullptr, nullptr);
  }
  m_impl->thread = std::jthread([impl = m_impl.get()](const std::stop_token& stop) { impl->read(stop); });
}

RecordingStrip::~RecordingStrip() = default;

int RecordingStrip::pollFd() const { return m_impl->ready.pollFd(); }

std::vector<RecordingStrip::Picture> RecordingStrip::dispatch() {
  m_impl->ready.drain();
  const std::scoped_lock lock(m_impl->mutex);
  return std::exchange(m_impl->pictures, {});
}
