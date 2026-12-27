#pragma once

#include "capture/capture_session.h"
#include "capture/screenshot_image.h"
#include "render/core/texture_handle.h"

#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct wl_surface;

namespace capture {

  // What the user set for one picture; the caller defines it, and the ports that need it read it.
  struct CaptureSettings;

  // One picture, from the Print or the editor to its delivery.
  struct CaptureJob {
    capture_session::Outputs outputs{.clipboard = false, .file = false};
    // The pointer is part of the picture.
    bool pointer = false;
    // The user may still change `pointer` while picking.
    bool adjustable = false;
    std::shared_ptr<const CaptureSettings> settings;
    // The file of the picture, also the name that the user's command is told. Set once the target is known.
    std::optional<std::filesystem::path> path;
    // Runs once when a delivery ends, with whether the clipboard or a file has the picture.
    std::function<void(bool delivered)> done;
  };

  struct EncodedPicture {
    // For the clipboard and the user's command; null when neither takes the picture.
    std::shared_ptr<const std::vector<std::uint8_t>> png;
    // The bytes of the file; empty without a file.
    std::string file;
    // Set when the picture could not be encoded.
    std::string error;
  };

  struct Picture {
    // Set for the pictures of an EachScreenTarget: the screen that the picture shows.
    std::string output;
    ScreenshotImage image;
  };

  // What a still holds, for the overlay to show and to pick from. The textures live as long as the still.
  struct HeldView {
    struct Screen {
      // The connector name.
      std::string output;
      // Buffer pixels for each logical one.
      double scale = 1.0;
      // Of the held buffer, which is in the screen's own orientation.
      int width = 0;
      int height = 0;
      std::int32_t transform = 0;
      // The held pixels; no id when they would not show in their own colours.
      TextureId texture;
    };
    struct Window {
      std::string identifier;
      // In global logical coordinates, with the title bar.
      LogicalRect box;
      int cornerRadius = 0;
      // Bottom first.
      std::uint32_t stacking = 0;
      // Premultiplied alpha.
      TextureId texture;
    };
    std::vector<Screen> screens;
    std::vector<Window> windows;
    // The screens go on under the overlay, which then draws each held picture as its own ground.
    bool live = false;
  };

  // The screens of one session, held still while this object lives. Any of its callbacks may destroy it, and none
  // runs after that.
  class HeldStill {
  public:
    // One picture, or one for each screen of an EachScreenTarget.
    using Pictures = std::expected<std::vector<Picture>, std::string>;

    virtual ~HeldStill() = default;
    // The pixels that stood still under `target`; `done` runs once. `pointer` puts the pointer into the picture; with
    // `toggle` the picture comes both with and without it.
    virtual void
    read(const capture_session::Target& target, bool pointer, bool toggle, std::function<void(Pictures)> done) = 0;
    // A layer surface of this client that is drawn over the held picture of its screen.
    virtual void addOverlay(wl_surface* surface) = 0;
    // Nothing for a still that holds no pixels of its own.
    [[nodiscard]] virtual HeldView view() const { return {}; }
  };

  struct StillFailure {
    // The session is locked: the user waits for no picture.
    bool locked = false;
    bool screenRemoved = false;
    std::string reason = {};
  };

  class StillPort {
  public:
    virtual ~StillPort() = default;
    // Holds every screen, ready for read() with these arguments. `done` runs with nothing once the screens are held,
    // and with the failure when they cannot be held or stop being held.
    [[nodiscard]] virtual std::unique_ptr<HeldStill>
    take(bool pointer, bool toggle, std::function<void(std::optional<StillFailure>)> done) = 0;
  };

  struct PageFailure {
    // The user closed the page.
    bool cancelled = false;
    bool screenRemoved = false;
    std::string reason = {};
  };
  using PageResult = std::expected<Picture, PageFailure>;

  // One page that grows while its area is scrolled, as long as this object lives. Its callback runs once; it may
  // destroy the object, and nothing runs after that.
  class GrowingPage {
  public:
    virtual ~GrowingPage() = default;
    // Takes what is on the screen now into the page and answers with the page. A second call does nothing.
    virtual void finish() = 0;
  };

  class PagePort {
  public:
    virtual ~PagePort() = default;
    [[nodiscard]] virtual std::unique_ptr<GrowingPage>
    grow(const capture_session::PageTarget& target, std::function<void(PageResult)> done) = 0;
  };

  class OverlayPort {
  public:
    virtual ~OverlayPort() = default;
    // The still was asked for: gets everything ready that needs no picture, unseen until show() or close().
    virtual void prepare(capture_session::SessionId session, capture_session::PickMode mode) = 0;
    // Answers with CaptureSession::selected() or cancelled().
    virtual void show(capture_session::SessionId session, HeldStill& still) = 0;
    virtual void close(capture_session::SessionId session) = 0;
    virtual void focus(capture_session::SessionId session) = 0;
    // Shows the timer; answers with CaptureSession::countedDown() or cancelled().
    virtual void countDown(capture_session::SessionId session, std::uint8_t seconds) = 0;
    virtual void stopCountdown(capture_session::SessionId session) = 0;
  };

  class ClipboardPort {
  public:
    virtual ~ClipboardPort() = default;
    // The selection is this picture's from now on, and a paste of it waits for fill(). The error is for the user.
    [[nodiscard]] virtual std::expected<void, std::string> offer(capture_session::SessionId session) = 0;
    // Both do nothing for an offer that was never made or is over.
    virtual void fill(capture_session::SessionId session, std::shared_ptr<const std::vector<std::uint8_t>> png) = 0;
    virtual void end(capture_session::SessionId session) = 0;
  };

  class EncodePort {
  public:
    virtual ~EncodePort() = default;
    virtual void encode(
        std::shared_ptr<const ScreencopyImage> image, const CaptureJob& job,
        std::function<void(EncodedPicture)> done
    ) = 0;
  };

  class FilePort {
  public:
    virtual ~FilePort() = default;
    // Puts the whole file there or leaves what was there.
    virtual void write(const std::filesystem::path& path, std::string bytes, std::function<void(bool ok)> done) = 0;
  };

  // What the rest of the shell does for a session.
  class CaptureShell {
  public:
    virtual ~CaptureShell() = default;
    // A file name for a picture of `target` that no other picture has; nothing when no output needs one.
    [[nodiscard]] virtual std::optional<std::filesystem::path>
    filePath(const CaptureJob& job, const capture_session::Target& target) = 0;
    // A picture of `target` is being taken.
    virtual void shutter(const capture_session::Target& target) = 0;
    // Gives the picture to the user's command, when one is set.
    virtual void pipe(const CaptureJob& job, std::shared_ptr<const std::vector<std::uint8_t>> png) = 0;
    virtual void
    saved(capture_session::SessionId session, const CaptureJob& job, const std::filesystem::path& path) = 0;
    // Called before a still is taken or a page grows, and when the last of them ends.
    virtual void stillAhead() {}
    virtual void stillOver() {}
    // A picture that goes to the clipboard or a file, before its encode is done; then its encoded bytes. `scale` is its
    // pixels for each logical one.
    virtual void previewReady(
        capture_session::SessionId /*session*/, const CaptureJob& /*job*/,
        std::shared_ptr<const ScreencopyImage> /*image*/, double /*scale*/, bool /*copyPending*/,
        const std::optional<std::string>& /*copyError*/
    ) {}
    virtual void previewEncoded(
        capture_session::SessionId /*session*/, bool /*copied*/,
        std::shared_ptr<const std::vector<std::uint8_t>> /*png*/
    ) {}
    virtual void
    failed(capture_session::SessionId session, capture_session::Failure failure, const std::string& reason) = 0;
    virtual void edit(std::vector<Picture> pictures, CaptureJob job) = 0;
  };

  struct CapturePorts {
    StillPort& still;
    PagePort& page;
    OverlayPort& overlay;
    ClipboardPort& clipboard;
    EncodePort& encoder;
    FilePort& files;
    CaptureShell& shell;
  };

  // The one owner of the capture session's state: feeds every event to capture_session::transition() and carries out
  // the effects. What it holds besides the state belongs to a session and goes with it.
  class CaptureSession {
  public:
    explicit CaptureSession(CapturePorts ports);
    ~CaptureSession();
    CaptureSession(const CaptureSession&) = delete;
    CaptureSession& operator=(const CaptureSession&) = delete;

    // With a target it waits for a picture that is being picked or read; without one it is dropped then.
    void print(capture_session::PrintKind kind, CaptureJob job);
    // A picture that is already in memory, the editor's.
    void deliver(ScreencopyImage image, CaptureJob job);
    void selected(
        capture_session::SessionId session, capture_session::Target target,
        std::optional<capture_session::Outputs> outputs = std::nullopt, std::uint8_t delay = 0
    );
    // What the user changed about the picture while picking it, before selected().
    void adjust(capture_session::SessionId session, bool pointer, std::shared_ptr<const CaptureSettings> settings);
    void countedDown(capture_session::SessionId session);
    void cancelled(capture_session::SessionId session);
    void screenLocked();
    // Closes the overlay and releases every still; nothing is heard from the session afterwards.
    void shutdown();

    [[nodiscard]] const capture_session::State& state() const noexcept { return m_state; }
    // The job of a session that goes on; nullptr once it is over.
    [[nodiscard]] const CaptureJob* job(capture_session::SessionId session) const;
    [[nodiscard]] bool reserves(const std::filesystem::path& path) const;

  private:
    // What one session holds: its job and the picture on its way.
    struct Work {
      CaptureJob job;
      std::vector<Picture> pictures = {};
      EncodedPicture encoded = {};
      // The encoded picture was handed on.
      bool published = false;
      bool copyOffered = false;
      std::optional<std::string> copyError = std::nullopt;
      std::optional<capture_session::Failure> failure = std::nullopt;
    };
    struct Queued {
      capture_session::Event event;
      // The work of the session that the event starts.
      std::optional<Work> work;
    };

    // An event that arrives while another one is carried out waits its turn.
    void feed(capture_session::Event event, std::optional<Work> work = std::nullopt);
    void run(const capture_session::Effect& effect);
    void forgetFinished();

    CapturePorts m_ports;
    capture_session::State m_state;
    std::map<capture_session::SessionId, Work> m_work;
    std::map<capture_session::SessionId, std::unique_ptr<HeldStill>> m_stills;
    std::map<capture_session::SessionId, std::unique_ptr<GrowingPage>> m_pages;
    std::deque<Queued> m_queue;
    // Prints with a target that came while another picture is picked or read: each has its turn after it.
    std::deque<Queued> m_waiting;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace capture
