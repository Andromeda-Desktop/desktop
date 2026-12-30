#pragma once

#include "wayland/capture_transform.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <sys/types.h>
#include <vector>

struct wl_buffer;
struct wl_display;
struct wl_output;
struct ext_image_capture_source_v1;
struct ext_image_copy_capture_session_v1;
struct ext_image_copy_capture_frame_v1;

struct ext_image_copy_capture_cursor_session_v1;
struct andromeda_remote_input_session_v1;
class PollLoop;

namespace xdpu {

  struct OutputInfo {
    std::string name;
    std::string description;
    // Current mode size in buffer pixels, and the wl_output.geometry position
    // (wlroots compositors always report 0,0).
    int32_t width = 0;
    int32_t height = 0;
    int32_t x = 0;
    int32_t y = 0;
    // Layout position and size in logical coordinates, from xdg-output; zero
    // until the compositor reports them.
    int32_t logicalX = 0;
    int32_t logicalY = 0;
    int32_t logicalWidth = 0;
    int32_t logicalHeight = 0;
  };

  struct ToplevelInfo {
    std::string identifier;
    std::string appId;
    std::string title;
  };

  struct CaptureBuffer {
    struct wl_buffer* wlBuffer = nullptr;
    uint32_t format = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t transform = 0;
    void* data = nullptr;
    size_t size = 0;
  };

  struct DmabufPlane {
    int fd = -1;
    uint32_t stride = 0;
    uint32_t offset = 0;
  };

  struct CaptureConstraints {
    uint32_t bufferWidth = 0;
    uint32_t bufferHeight = 0;
    uint32_t transform = 0;           // wl_output.transform of the raw capture buffer
    std::vector<uint32_t> shmFormats; // DRM fourcc, converted from wl_shm.format on receipt
    dev_t dmabufDevice = 0;

    struct DmabufFormat {
      uint32_t format = 0;
      uint64_t modifier = 0;

      bool operator==(const DmabufFormat&) const = default;
    };

    std::vector<DmabufFormat> dmabufFormats;

    bool operator==(const CaptureConstraints&) const = default;
  };

  enum class CaptureCursorMode {
    Hidden,
    Embedded,
    Metadata,
  };

  struct CursorMetadata {
    bool visible = false;
    int32_t x = 0;
    int32_t y = 0;
    int32_t hotspotX = 0;
    int32_t hotspotY = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t format = 0;
    std::vector<uint8_t> pixels;
  };

  using ConstraintsCallback = std::function<void(const CaptureConstraints&)>;
  using FrameReadyCallback =
      std::function<void(CaptureBuffer& buf, uint64_t presentationTimeSec, uint32_t presentationTimeNsec)>;
  enum class CaptureFailureReason {
    Retry,
    ConstraintsChanged,
    Stopped,
  };

  using FrameFailedCallback = std::function<void(CaptureFailureReason reason)>;
  using CaptureStoppedCallback = std::function<void()>;

  class WaylandContext {
  public:
    // Watches the display fd on `loop` and quits it when the compositor connection closes.
    explicit WaylandContext(PollLoop& loop);
    ~WaylandContext();

    WaylandContext(const WaylandContext&) = delete;
    WaylandContext& operator=(const WaylandContext&) = delete;

    wl_display* display() const;
    bool connected() const;
    // No compositor answered, or it closed the display: it ended, crashed or restarts. A protocol error is not one.
    bool displayGone() const;
    const std::vector<OutputInfo>& outputs() const;
    const std::vector<ToplevelInfo>& toplevels() const;
    // Compositor-reported focused output, marked `"focused": true` in the chooser request.
    void setFocusedOutput(std::optional<std::string> name);
    // Compositor-reported windows whose capture shows nothing, marked `"capture_blocked": true` in the chooser request.
    void setCaptureBlocked(std::set<std::string> identifiers);

    // The asking app, for the picker's header, parent sheet and option rows; empty fields are left out.
    struct ChooserCaller {
      std::string appId;
      std::string parentWindow;
      std::string cursorMode; // "hidden", "embedded" or "metadata"; empty: the picker shows no Show Pointer row
      bool canRemember = false;
      bool remember = false; // the switch's first position
      bool canShareSound = false;
      bool shareSound = false;
    };
    std::string buildChooserJson(uint32_t sourceTypes, bool multiple, const ChooserCaller& caller) const;

    struct Impl;
    struct CursorCapture;
    struct CaptureSession {
      CaptureSession(
          Impl& impl, ext_image_capture_source_v1* source, ext_image_copy_capture_session_v1* session,
          ConstraintsCallback constraintsCb
      );
      ~CaptureSession();

      [[nodiscard]] bool hasCursorMetadata() const;
      [[nodiscard]] const CursorMetadata* cursorMetadata() const;

      Impl& impl;
      std::shared_ptr<char> frameLifetime = std::make_shared<char>();
      uint64_t transformRevision = 0;
      ext_image_capture_source_v1* source = nullptr;
      struct wl_output* output = nullptr; // observed only while registered with impl
      ext_image_copy_capture_session_v1* session = nullptr;
      std::unique_ptr<CursorCapture> cursor;
      CaptureConstraints constraints;
      CaptureConstraints pendingConstraints;
      ConstraintsCallback constraintsCb;
      CaptureStoppedCallback stoppedCb;
      bool stopped = false;
    };
    std::unique_ptr<CaptureSession>
    createOutputCapture(const std::string& outputName, CaptureCursorMode cursorMode, ConstraintsCallback constraintsCb);
    std::unique_ptr<CaptureSession> createToplevelCapture(
        const std::string& identifier, CaptureCursorMode cursorMode, ConstraintsCallback constraintsCb
    );
    // A window capture whose buffers fit maxWidth x maxHeight (both positive) when the compositor offers
    // andromeda_toplevel_thumbnail_manager_v1; otherwise the full-size capture of createToplevelCapture.
    std::unique_ptr<CaptureSession> createToplevelThumbnailCapture(
        const std::string& identifier, CaptureCursorMode cursorMode, uint32_t maxWidth, uint32_t maxHeight,
        ConstraintsCallback constraintsCb
    );
    struct CaptureFrame {
      ext_image_copy_capture_frame_v1* frame = nullptr;
      CaptureBuffer buffer;
      CaptureSession* owner = nullptr;
      std::weak_ptr<char> ownerLifetime;
      uint64_t transformRevision = 0;
      FrameReadyCallback onReady;
      FrameFailedCallback onFailed;
      uint64_t presentationSec = 0;
      uint32_t presentationNsec = 0;

      CaptureFrame() = default;
      ~CaptureFrame();
      CaptureFrame(const CaptureFrame&) = delete;
      CaptureFrame& operator=(const CaptureFrame&) = delete;
    };

    // Returns an owning frame handle.  Destroy it to cancel a pending capture.
    // Callbacks fire at most once; after that the frame proxy is already destroyed.
    // damageBuffer forces a full-buffer copy; false waits for new content.
    std::unique_ptr<CaptureFrame> captureFrame(
        CaptureSession& session, struct wl_buffer* buffer, bool damageBuffer, FrameReadyCallback onReady,
        FrameFailedCallback onFailed
    );
    void requestCursorFrame(CaptureSession& session);

    // One andromeda_remote_input_v1 session: the compositor asks the user and hands out EIS fds.
    class RemoteInputSession {
    public:
      struct Events {
        std::function<void(uint32_t persistMode, std::string token)> grant;
        std::function<void(uint32_t status, uint32_t capabilities)> started;
        std::function<void(bool paused)> paused;
        std::function<void(uint32_t request, int fd)> eisFd; // the handler owns fd
        std::function<void(uint32_t request, uint32_t status)> result;
        std::function<void()> closed;
      };
      RemoteInputSession(WaylandContext& context, andromeda_remote_input_session_v1* proxy, Events events);
      ~RemoteInputSession();
      RemoteInputSession(const RemoteInputSession&) = delete;
      RemoteInputSession& operator=(const RemoteInputSession&) = delete;

      void setPersistence(uint32_t persistMode, const std::string& restoreToken, const std::string& instance);
      void start(const std::string& application, uint32_t capabilities);
      // Returns the request id that eis_fd or result answers.
      uint32_t connectEis();

      WaylandContext& context;
      andromeda_remote_input_session_v1* proxy = nullptr;
      Events events;
      uint32_t nextRequest = 1;
    };
    // nullptr when the compositor does not offer the bridge to this binary.
    std::unique_ptr<RemoteInputSession> createRemoteInputSession(RemoteInputSession::Events events);
    // Ends mode-one remote input grants issued for this application instance (its D-Bus peer is gone).
    void expireRemoteInputScope(const std::string& instance);

    // The seat's selection through one ext_data_control_v1 device. Own sources have ids; the owner of the selection
    // is settled after a roundtrip, so a selection another client set meanwhile never counts as own.
    class Clipboard {
    public:
      struct Events {
        // The selection changed; `owner` is the own source that holds it, or 0.
        std::function<void(const std::vector<std::string>& mimeTypes, uint64_t owner)> selection;
        // A reader wants `mimeType` from an own source; the handler owns fd.
        std::function<void(uint64_t source, const std::string& mimeType, int fd)> send;
        std::function<void(uint64_t source)> cancelled;
        // The compositor ended the device: this clipboard does nothing more.
        std::function<void()> finished;
      };
      struct State;
      Clipboard(WaylandContext& context, std::unique_ptr<State> state);
      ~Clipboard();
      Clipboard(const Clipboard&) = delete;
      Clipboard& operator=(const Clipboard&) = delete;

      // Offers the selection in these types; returns the source id.
      uint64_t offer(const std::vector<std::string>& mimeTypes);
      // Destroys an own source; the compositor clears the selection when it held it.
      void withdraw(uint64_t source);
      // The read end of a pipe that receives the selection as mimeType; -1 when the selection lacks that type.
      int receive(const std::string& mimeType);
      const std::vector<std::string>& mimeTypes() const;
      uint64_t owner() const;
      bool ended() const;

    private:
      WaylandContext& m_context;
      std::unique_ptr<State> m_state;
    };
    // nullptr when the compositor offers no ext_data_control_manager_v1 or seat to this binary.
    std::unique_ptr<Clipboard> createClipboard(Clipboard::Events events);

    struct ScreenshotResult {
      std::vector<uint8_t> pixels;
      uint32_t width = 0;
      uint32_t height = 0;
      uint32_t stride = 0;
      uint32_t format = 0;
      uint32_t transform = 0; // wl_output.transform of the captured content
    };

    struct wl_buffer* createDmabufBuffer(
        uint32_t width, uint32_t height, uint32_t format, uint64_t modifier, const std::vector<DmabufPlane>& planes
    );
    // `format` is a DRM fourcc; the wl_shm.format value is derived internally.
    struct wl_buffer*
    createShmBuffer(uint32_t width, uint32_t height, uint32_t format, uint32_t stride, int fd, size_t size);

    void roundtrip();
    void flush();

    static WaylandContext* defaultContext();
    static uint32_t preferredShmFormat(const std::vector<uint32_t>& formats);

  private:
    WaylandContext();

    std::unique_ptr<Impl> m_impl;
  };

} // namespace xdpu
