#pragma once

#include "wayland/wayland.h"

#include <cstdint>
#include <functional>
#include <memory>

struct pw_buffer;
struct pw_context;
struct pw_loop;

class PollLoop;

namespace xdpu {

  class PipeWireStream;

  class PipeWireContext {
  public:
    explicit PipeWireContext(PollLoop& loop);
    ~PipeWireContext();

    PipeWireContext(const PipeWireContext&) = delete;
    PipeWireContext& operator=(const PipeWireContext&) = delete;

    struct pw_loop* pwLoop() const;
    // Null when PipeWire could not start.
    [[nodiscard]] pw_context* context() const;

    std::unique_ptr<PipeWireStream> createStream(
        uint32_t width, uint32_t height, const CaptureConstraints& constraints, uint32_t maxFps, bool cursorMetadata
    );
    [[nodiscard]] bool supportsCursorMetadata() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
  };

  class PipeWireStream {
  public:
    struct Impl;

    ~PipeWireStream();

    PipeWireStream(const PipeWireStream&) = delete;
    PipeWireStream& operator=(const PipeWireStream&) = delete;

    // 0 until PipeWire has answered; onNode tells when.
    uint32_t nodeId() const;

    struct pw_buffer* dequeueBuffer();
    void queueBuffer(struct pw_buffer* buf);
    void discardBuffer(struct pw_buffer* buf);
    bool prepareFrame(struct pw_buffer* buffer, uint32_t transform);
    bool reconfigure(const CaptureConstraints& constraints);
    bool setActive(bool active);
    void disconnect();
    bool connected() const;
    // Unlike connected(), false while PAUSED (no user pulling frames).
    [[nodiscard]] bool streaming() const;
    void triggerProcess();

    CaptureBuffer* captureBuffer(struct pw_buffer* buffer) const;
    bool bufferMatches(struct pw_buffer* buffer, const CaptureConstraints& constraints) const;
    void setCursorMetadata(struct pw_buffer* buffer, const CursorMetadata* metadata);
    bool ownsBuffer(struct pw_buffer* buffer) const;
    Impl* implForCallbacks() const;

    std::function<void()> onProcessRequest;
    std::function<void(struct pw_buffer*)> onAddBuffer;
    std::function<void(struct pw_buffer*)> onRemoveBuffer;
    // The stream failed or PipeWire ended it (node destroyed, daemon gone); clear it before disconnect().
    // Runs inside the stream's own state callback: the stream must not be destroyed before it returns.
    std::function<void()> onLost;
    // PipeWire gave the stream its node. Runs inside the state callback, like onLost.
    std::function<void()> onNode;

  private:
    friend class PipeWireContext;
    explicit PipeWireStream(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> m_impl;
  };

} // namespace xdpu
