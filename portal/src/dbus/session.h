#pragma once

#include "dbus/request.h"
#include "wayland/wayland.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace xdpu {

  class PipeWireStream;

  enum class RestoreDataVersion : uint32_t {
    // Windows stored as app_id, which names an application that may have multiple windows.
    AppIdOnly = 1,
    // Windows stored with the ext-foreign-toplevel identifier.
    Identifier = 2,
  };

  inline constexpr RestoreDataVersion kRestoreDataVersion = RestoreDataVersion::Identifier;

  constexpr std::optional<RestoreDataVersion> restoreDataVersionFromWire(uint32_t wire) {
    switch (static_cast<RestoreDataVersion>(wire)) {
    case RestoreDataVersion::AppIdOnly:
    case RestoreDataVersion::Identifier:
      return static_cast<RestoreDataVersion>(wire);
    }
    return std::nullopt;
  }

  class Session {
  public:
    enum class DynamicMode : uint8_t {
      Static,
      Manual,
      FollowWindow,
      FollowOutput,
    };

    enum class SourceKind : uint32_t {
      Monitor = 1,
      Window = 2,
    };

    struct Selection {
      SourceKind kind = SourceKind::Monitor;
      std::string output;
      std::string identifier;
      std::string appId;
      std::string title;
      int32_t x = 0;
      int32_t y = 0;
      int32_t width = 0;
      int32_t height = 0;
    };

    // The picker's option rows, kept with a remembered share.
    struct Choices {
      std::optional<bool> showPointer;
      bool shareSound = false;
    };

    struct StreamResult {
      uint32_t nodeId = 0;
      uint32_t sourceType = 1;
      int32_t x = 0;
      int32_t y = 0;
      int32_t width = 0;
      int32_t height = 0;
      std::string mappingId;
    };

    using ClosedHandler = std::function<void()>;

    // `owner` is the unique bus name that created the session; only it may use the session.
    Session(
        sdbus::IConnection& connection, std::string path, std::string appId, std::string owner,
        ClosedHandler closedHandler
    );
    ~Session();

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    Session(Session&&) = delete;
    Session& operator=(Session&&) = delete;

    const std::string& path() const;
    const std::string& appId() const;
    const std::string& owner() const;
    bool closed() const;
    /// Open -> Started; false when the session already started or closed (Start is allowed once).
    bool beginStart();

    void setSelectionOptions(
        uint32_t sourceTypes, bool multiple, uint32_t cursorMode, uint32_t persistMode,
        std::vector<Selection> restoreSelections
    );
    // True once ScreenCast.SelectSources ran; a RemoteDesktop session then also shares the screen.
    bool sourcesSelected() const;
    uint32_t sourceTypes() const;
    bool multiple() const;
    uint32_t cursorMode() const;
    uint32_t persistMode() const;
    // The picker's Show Pointer and Remember answers override what the app asked for.
    void setCursorMode(uint32_t cursorMode);
    void setPersistMode(uint32_t persistMode);
    const std::vector<Selection>& restoreSelections() const;
    // RemoteDesktop keeps the sources in its own restore data; the frontend sends ScreenCast none for its sessions.
    void setRestoreSelections(std::vector<Selection> restoreSelections);
    void setRestoreChoices(const Choices& choices);
    const Choices& restoreChoices() const;

    bool shareSound() const;
    void setShareSound(bool shareSound);
    // `hold` starts the sound, which plays until its result is released (ShareSound::hold). The session keeps it only
    // while a stream has a source: a closed window or a cleared target ends the sound with the picture.
    void setSound(std::function<std::shared_ptr<void>()> hold);

    void setSelections(std::vector<Selection> selections);
    const std::vector<Selection>& selections() const;

    bool addStream(
        WaylandContext& wayland, std::unique_ptr<WaylandContext::CaptureSession> capture,
        std::unique_ptr<PipeWireStream> stream, const CaptureConstraints& constraints, const Selection& selection,
        CaptureCursorMode cursorMode, uint32_t maxFps, DynamicMode dynamicMode, ClosedHandler backendClosedHandler
    );
    // Runs `ready` once PipeWire gave every stream its node: at once, or later when it is busy. Never when the streams
    // end first.
    void whenNodesKnown(std::function<void()> ready);
    std::vector<StreamResult> streamResults() const;
    void setDynamicTarget(const std::optional<Selection>& target);
    void setDynamicMode(DynamicMode mode);
    void setFollowTarget(DynamicMode mode, const std::optional<Selection>& target);
    [[nodiscard]] bool hasDynamicStreams() const;
    [[nodiscard]] std::optional<DynamicMode> dynamicMode() const;

    sdbus::Variant restoreDataVariant() const;

    void clearStreams();
    void close();
    void closeByBackend();

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
  };

} // namespace xdpu
