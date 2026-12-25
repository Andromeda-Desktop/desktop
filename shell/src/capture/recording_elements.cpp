#include "capture/recording_elements.h"

#include "core/log.h"

#include <string_view>

namespace recording {
  namespace {

    constexpr Logger kLog("recording");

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

} // namespace recording
