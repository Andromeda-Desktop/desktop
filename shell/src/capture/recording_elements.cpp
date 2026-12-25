#include "capture/recording_elements.h"

#include "core/log.h"

#include <string_view>

namespace recording {
  namespace {

    constexpr Logger kLog("recording");

    // openh264dec does not say that black is 16 and white 235, as in any video, and everything would look washed out.
    GstPadProbeReturn onDecoded(GstPad* /*pad*/, GstPadProbeInfo* info, gpointer /*self*/) {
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

  } // namespace

  GstElement* ElementMaker::add(const char* factory, GstElement* bin) {
    GstElement* element = gstreamer().gst_element_factory_make(factory, nullptr);
    if (element == nullptr) {
      if (m_missing.empty()) {
        m_missing = factory;
      }
      return nullptr;
    }
    gstreamer().gst_bin_add(GST_BIN_CAST(bin != nullptr ? bin : m_pipeline), element);
    return element;
  }

  GstElement* ElementMaker::first(std::initializer_list<const char*> factories) {
    for (const char* factory : factories) {
      if (GstElement* element = gstreamer().gst_element_factory_make(factory, nullptr); element != nullptr) {
        gstreamer().gst_bin_add(GST_BIN_CAST(m_pipeline), element);
        return element;
      }
    }
    return nullptr;
  }

  GstElement* ElementMaker::only(GstCaps* caps, GstElement* bin) {
    GstElement* filter = add("capsfilter", bin);
    if (filter != nullptr) {
      g_object_set(filter, "caps", caps, nullptr);
    }
    gstreamer().gst_caps_unref(caps);
    return filter;
  }

  GstCaps* ElementMaker::nv12(const char* feature) {
    GstCaps* caps = gstreamer().gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", nullptr);
    if (feature != nullptr) {
      gstreamer().gst_caps_set_features(caps, 0, gstreamer().gst_caps_features_new_single_static_str(feature));
    }
    return caps;
  }

  bool ElementMaker::link(const std::vector<GstElement*>& chain) {
    for (std::size_t i = 1; i < chain.size(); ++i) {
      if (chain[i - 1] == nullptr || chain[i] == nullptr || !gstreamer().gst_element_link(chain[i - 1], chain[i])) {
        return false;
      }
    }
    return true;
  }

  VideoEncoder addVideoEncoder(ElementMaker& make, bool software) {
    GstElement* encoder = nullptr;
    std::string_view name;
    for (const char* factory : {"vah264enc", "vah264lpenc", "nvh264enc", "x264enc"}) {
      name = factory;
      if (!software || name == "x264enc") {
        encoder = make.first({factory});
      }
      if (encoder != nullptr) {
        break;
      }
    }
    if (encoder == nullptr) {
      return {};
    }
    kLog.info("encoding with {}", name);
    if (name == "x264enc") {
      gstreamer().gst_util_set_object_arg(G_OBJECT(encoder), "tune", "zerolatency");
      gstreamer().gst_util_set_object_arg(G_OBJECT(encoder), "speed-preset", "ultrafast");
      gstreamer().gst_util_set_object_arg(G_OBJECT(encoder), "pass", "qual");
    }
    const bool va = name.starts_with("va");
    const char* convert = va ? "vapostproc" : "videoconvertscale";
    GstElement* fit = make.add(convert);
    GstElement* size = make.only(ElementMaker::nv12(va ? "memory:VAMemory" : nullptr));
    return {.chain = {fit, size, encoder, make.add("h264parse")}, .fit = fit, .size = size, .convert = convert};
  }

  std::vector<GstElement*> addVideoDecoder(ElementMaker& make, bool software, GstElement** first) {
    GstElement* element = software ? make.first({"openh264dec", "avdec_h264"})
                                   : make.first({"vah264dec", "nvh264dec", "openh264dec", "avdec_h264"});
    if (element != nullptr) {
      GstPad* pad = gstreamer().gst_element_get_static_pad(element, "src");
      gstreamer().gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, onDecoded, nullptr, nullptr);
      gstreamer().gst_object_unref(pad);
    }
    *first = make.add("queue");
    return {*first, make.add("h264parse"), element};
  }

} // namespace recording
