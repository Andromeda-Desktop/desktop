#pragma once

#include <memory>
#include <string>

struct pw_context;

namespace xdpu {

  // Adds the computer's sound to the microphone streams of apps that share the screen (sound_routes.h). Connected to
  // PipeWire only while a share holds it; the links end with the last hold of the app.
  class ShareSound {
  public:
    explicit ShareSound(pw_context* context);
    ~ShareSound();

    ShareSound(const ShareSound&) = delete;
    ShareSound& operator=(const ShareSound&) = delete;

    // Sound flows to `appId` until the returned hold is released; a hold may outlive this object.
    [[nodiscard]] std::shared_ptr<void> hold(const std::string& appId);

  private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
  };

} // namespace xdpu
