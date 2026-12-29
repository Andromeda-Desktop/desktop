#pragma once

#include <cstdint>
#include <optional>
#include <string>

struct wlr_idle_inhibitor_v1;
struct wlr_output;
struct wlr_surface;

namespace andromeda {

  class View;
  enum class ContentType;
  enum class Presence : uint8_t;

  // What windows, screens and workspaces report about use, so apps and screens may rest, and what they ask about
  // captures, which keep both awake. Server implements it.
  class ActivityPort {
  public:
    ActivityPort(const ActivityPort&) = delete;
    ActivityPort& operator=(const ActivityPort&) = delete;

    // Re-derive every toplevel's suspended state once the current dispatch settles, so a transition that hides and
    // shows a window within one dispatch never reaches the client.
    virtual void scheduleSuspensionSync() = 0;
    // Re-evaluate application idle inhibitors after a surface's presentation visibility changes.
    // `dying` is an inhibitor inside its destroy signal: wlroots unlinks it only after the signal.
    virtual void updateIdleInhibit(const wlr_idle_inhibitor_v1* dying) = 0;
    void updateIdleInhibit() { updateIdleInhibit(nullptr); }
    // Sends AppsBus `Game` and has the QoS tiers follow when the game that fills a screen changes.
    virtual void updateGame() = 0;
    // Looks off the main thread for a game's desktop entry that names `appId` as its window class, and tells every
    // window of that app id with View::gameEntryFound.
    virtual void findGameEntry(const std::string& appId) = 0;
    // Sends AppsBus `Presenting` when it changes: a non-shell capture session or a mirrored output exists.
    virtual void updatePresenting() = 0;
    // An input of the app QoS tiers changed (docs/qos.md §2).
    virtual void scheduleQos() = 0;
    // The user starts to reach hidden apps: frozen apps thaw until every hold ends (docs/qos.md §3).
    virtual void holdQosThawIntent(bool held) = 0;
    // Arms the 10 Hz frame-callback tick while a hidden view needs callbacks.
    virtual void armBackgroundFrameTimer() = 0;
    // Presence of the mapped view or layer surface that owns surface (root, subsurface or popup); nullopt for none or
    // while a presence sync is pending.
    [[nodiscard]] virtual std::optional<Presence> surfacePresence(wlr_surface* surface) const = 0;
    [[nodiscard]] virtual ContentType surfaceContentType(wlr_surface* surface) const = 0;

    // True while a client waits to read `output`'s next committed buffer: an image-copy session on the output, or a
    // pending screencopy or export-dmabuf frame.
    [[nodiscard]] virtual bool outputCaptureListening(const wlr_output* output) const = 0;
    // A capture waits to take the output's next buffer itself, past the renderer that would read its capture copy.
    [[nodiscard]] virtual bool outputExportPending(const wlr_output* output) const = 0;
    // True while a live cursor session is attached to a capture source of this output.
    [[nodiscard]] virtual bool hasCopyCaptureFor(const wlr_output* output) const = 0;
    // True while a live image-copy session reads `view`'s toplevel capture source.
    [[nodiscard]] virtual bool viewCaptured(const View& view) const = 0;
    // True while an overview card or a toplevel capture draws `view`'s content off the shared scene.
    [[nodiscard]] virtual bool viewDrawnOffscreen(const View& view) const = 0;
    // Marks the scene trees of the surfaces dsk_surface_v1 leaves out of captures; `changed` may have lost its mark.
    virtual void syncCaptureExclusion(wlr_surface* changed) = 0;
    void syncCaptureExclusion() { syncCaptureExclusion(nullptr); }

  protected:
    ActivityPort() = default;
    ~ActivityPort() = default;
  };

} // namespace andromeda
