#pragma once

#include "capture/gstreamer_api.h"

#include <initializer_list>
#include <string>
#include <vector>

// Building blocks that recording and saving a part of a recording share.
namespace recording {

  // Makes elements and puts them into a pipeline, and keeps the name of the first one that is not installed.
  class ElementMaker {
  public:
    explicit ElementMaker(GstElement* pipeline) : m_pipeline(pipeline) {}

    // Into `bin`, or into the pipeline. nullptr when it is not installed.
    GstElement* add(const char* factory, GstElement* bin = nullptr);
    // The first of them that is installed; it is not an error when none is.
    GstElement* first(std::initializer_list<const char*> factories);
    // A filter that lets only `caps` pass; takes them.
    GstElement* only(GstCaps* caps, GstElement* bin = nullptr);

    // Pictures as the encoders take them, in memory of the kind `feature` or in plain memory.
    [[nodiscard]] static GstCaps* nv12(const char* feature);
    // False when one is missing or two do not fit.
    [[nodiscard]] static bool link(const std::vector<GstElement*>& chain);

    [[nodiscard]] const std::string& missing() const { return m_missing; }

  private:
    GstElement* m_pipeline;
    std::string m_missing;
  };

  struct VideoEncoder {
    // Turns any picture into what the encoder takes, encodes it, and prepares it for a file. Empty: nothing here can.
    std::vector<GstElement*> chain;
    // The first two of the chain: what turns and scales a picture, and the filter that says to what.
    GstElement* fit = nullptr;
    GstElement* size = nullptr;
    // The element that turns pictures into the kind this encoder takes.
    const char* convert = nullptr;
  };
  // H.264 on the graphics card, or on the processor where no card can, or when `software` asks for it.
  [[nodiscard]] VideoEncoder addVideoEncoder(ElementMaker& make, bool software);
  // From compressed to raw pictures; `first` is the element that the compressed ones go to.
  [[nodiscard]] std::vector<GstElement*> addVideoDecoder(ElementMaker& make, bool software, GstElement** first);

} // namespace recording
