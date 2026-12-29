#include "dbus/screencast.h"

#include "andromeda/ipc.h"
#include "config/config.h"
#include "dbus/caller.h"
#include "dbus/name_owner_watch.h"
#include "dbus/request.h"
#include "dbus/session.h"
#include "dbus/session_table.h"
#include "dbus/share_grants.h"
#include "core/deferred_call.h"
#include "core/poll_loop.h"
#include "core/timer_manager.h"
#include "pipewire/pipewire.h"
#include "pipewire/share_sound.h"
#include "protocols/bus_names.h"
#include "wayland/wayland.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace xdpu {

  namespace {

    constexpr char kInterface[] = "org.freedesktop.impl.portal.ScreenCast";
    constexpr uint32_t kSourceMonitor = 1;
    constexpr uint32_t kSourceWindow = 2;
    constexpr uint32_t kAvailableSourceTypes = kSourceMonitor | kSourceWindow;
    constexpr uint32_t kCursorHidden = 1;
    constexpr uint32_t kCursorEmbedded = 2;
    constexpr uint32_t kCursorMetadata = 4;
    constexpr uint32_t kAvailableCursorModes = kCursorHidden | kCursorEmbedded | kCursorMetadata;

    using StreamTuple = sdbus::Struct<uint32_t, PortalResults>;
    using RestoreTuple = sdbus::Struct<std::string, uint32_t, sdbus::Variant>;

    std::vector<std::string>& trustedShells() {
      static std::vector<std::string> paths{XDPU_SHELL};
      return paths;
    }

    bool isShell(std::string_view program) {
      return !program.empty() && std::ranges::any_of(trustedShells(), [program](const std::string& path) {
        return path.ends_with('/') ? program.starts_with(path) : program == path;
      });
    }

    std::string firstLine(std::string_view text) {
      const size_t begin = text.find_first_not_of(" \t\r\n");
      if (begin == std::string_view::npos) {
        return {};
      }
      const size_t end = text.find_first_of("\r\n", begin);
      const std::string_view line =
          text.substr(begin, end == std::string_view::npos ? std::string_view::npos : end - begin);
      const size_t trimmedEnd = line.find_last_not_of(" \t");
      if (trimmedEnd == std::string_view::npos) {
        return {};
      }
      return std::string(line.substr(0, trimmedEnd + 1));
    }

    std::optional<std::string> dictString(const PortalResults& dict, const std::string& key) {
      const auto it = dict.find(key);
      if (it == dict.end() || !it->second.containsValueOfType<std::string>()) {
        return std::nullopt;
      }
      try {
        return it->second.get<std::string>();
      } catch (const std::exception&) {
        return std::nullopt;
      }
    }

    std::optional<bool> dictBool(const PortalResults& dict, const std::string& key) {
      const auto it = dict.find(key);
      return it != dict.end() && it->second.containsValueOfType<bool>() ? std::optional(it->second.get<bool>())
                                                                        : std::nullopt;
    }

    const OutputInfo* findOutput(const WaylandContext& wayland, const std::string& name) {
      const auto& outputs = wayland.outputs();
      const auto it = std::ranges::find_if(outputs, [&](const OutputInfo& output) { return output.name == name; });
      return it == outputs.end() ? nullptr : &*it;
    }

    const ToplevelInfo* findToplevelByIdentifier(const WaylandContext& wayland, const std::string& identifier) {
      const auto& toplevels = wayland.toplevels();
      const auto it = std::ranges::find_if(toplevels, [&](const ToplevelInfo& toplevel) {
        return toplevel.identifier == identifier;
      });
      return it == toplevels.end() ? nullptr : &*it;
    }

    Session::Selection selectionForOutput(const OutputInfo& output) {
      Session::Selection selection;
      selection.kind = Session::SourceKind::Monitor;
      selection.output = output.name;
      selection.title = output.description;
      // The portal reports stream position and size in compositor (logical)
      // coordinates.  Without xdg-output, fall back to the wl_output geometry.
      const bool logical = output.logicalWidth > 0 && output.logicalHeight > 0;
      selection.x = logical ? output.logicalX : output.x;
      selection.y = logical ? output.logicalY : output.y;
      selection.width = logical ? output.logicalWidth : output.width;
      selection.height = logical ? output.logicalHeight : output.height;
      return selection;
    }

    Session::Selection selectionForToplevel(const ToplevelInfo& toplevel) {
      Session::Selection selection;
      selection.kind = Session::SourceKind::Window;
      selection.identifier = toplevel.identifier;
      selection.appId = toplevel.appId;
      selection.title = toplevel.title;
      return selection;
    }

    std::optional<Session::Selection> parseWindowEntry(const PortalResults& entry, RestoreDataVersion version) {
      switch (version) {
      case RestoreDataVersion::AppIdOnly:
        // v1 identified windows by app_id, which names an application, not a window; prompt.
        return std::nullopt;

      case RestoreDataVersion::Identifier: {
        // The protocol guarantees a nonempty identifier, not a nonempty app_id.
        const auto identifier = dictString(entry, "identifier");
        if (!identifier || identifier->empty()) {
          return std::nullopt;
        }
        Session::Selection selection;
        selection.kind = Session::SourceKind::Window;
        selection.identifier = *identifier;
        selection.appId = dictString(entry, "app_id").value_or(std::string{});
        selection.title = dictString(entry, "title").value_or(std::string{});
        return selection;
      }
      }
      return std::nullopt;
    }

    std::optional<Session::Selection> parseMonitorEntry(const PortalResults& entry) {
      const auto output = dictString(entry, "output");
      if (!output || output->empty()) {
        return std::nullopt;
      }
      Session::Selection selection;
      selection.kind = Session::SourceKind::Monitor;
      selection.output = *output;
      selection.title = dictString(entry, "title").value_or(std::string{});
      return selection;
    }

    std::optional<Session::Selection> parseEntry(const PortalResults& entry, RestoreDataVersion version) {
      const auto kind = dictString(entry, "kind");
      if (!kind) {
        return std::nullopt;
      }
      if (*kind == "monitor") {
        return parseMonitorEntry(entry);
      }
      if (*kind == "window") {
        return parseWindowEntry(entry, version);
      }
      return std::nullopt;
    }

    struct RestoredShare {
      std::vector<Session::Selection> selections;
      Session::Choices choices;
    };

    RestoredShare parseRestoreData(const PortalResults& options) {
      const auto it = options.find("restore_data");
      if (it == options.end() || !it->second.containsValueOfType<RestoreTuple>()) {
        return {};
      }

      RestoreTuple restore;
      try {
        restore = it->second.get<RestoreTuple>();
      } catch (const std::exception&) {
        return {};
      }

      const auto version = restoreDataVersionFromWire(std::get<1>(restore));
      if (std::get<0>(restore) != "andromeda" || !version) {
        return {};
      }

      std::vector<PortalResults> entries;
      try {
        if (!std::get<2>(restore).containsValueOfType<std::vector<PortalResults>>()) {
          return {};
        }
        entries = std::get<2>(restore).get<std::vector<PortalResults>>();
      } catch (const std::exception&) {
        return {};
      }

      RestoredShare share;
      share.selections.reserve(entries.size());
      for (const PortalResults& entry : entries) {
        const auto selection = parseEntry(entry, *version);
        if (!selection) {
          return {};
        }
        share.selections.push_back(*selection);
        // Every entry carries the same choices.
        share.choices = {.showPointer = dictBool(entry, "show_pointer"),
                         .shareSound = dictBool(entry, "share_sound").value_or(false)};
      }
      return share;
    }

    std::optional<Session::Selection>
    resolveSelection(const WaylandContext& wayland, const Session::Selection& stored) {
      switch (stored.kind) {
      case Session::SourceKind::Monitor:
        if (const OutputInfo* output = findOutput(wayland, stored.output)) {
          return selectionForOutput(*output);
        }
        return std::nullopt;

      case Session::SourceKind::Window:
        if (const ToplevelInfo* toplevel = findToplevelByIdentifier(wayland, stored.identifier)) {
          return selectionForToplevel(*toplevel);
        }
        return std::nullopt;
      }
      return std::nullopt;
    }

    // Refused whole rather than narrowed: dropping a source the user chose is a
    // silent substitution, and which one got dropped would depend on entry order.
    std::vector<Session::Selection> resolveRestoreSelections(
        const WaylandContext& wayland, const std::vector<Session::Selection>& restore, bool multiple,
        uint32_t sourceTypes
    ) {
      if (restore.empty() || (!multiple && restore.size() > 1)) {
        return {};
      }
      // A source of a type the session did not request is refused like any unresolvable one.
      if (std::ranges::any_of(restore, [&](const Session::Selection& stored) {
            const uint32_t sourceType = stored.kind == Session::SourceKind::Monitor ? kSourceMonitor : kSourceWindow;
            return (sourceTypes & sourceType) == 0;
          })) {
        return {};
      }

      std::vector<Session::Selection> matches;
      matches.reserve(restore.size());
      for (const Session::Selection& stored : restore) {
        const auto live = resolveSelection(wayland, stored);
        if (!live) {
          return {};
        }
        matches.push_back(*live);
      }
      return matches;
    }

    // An app that asked for no pointer gets it embedded when the user wants it shown.
    void applyChoices(Session& session, const Session::Choices& choices) {
      if (choices.showPointer == false) {
        session.setCursorMode(kCursorHidden);
      } else if (choices.showPointer == true && session.cursorMode() == kCursorHidden) {
        session.setCursorMode(kCursorEmbedded);
      }
      session.setShareSound(choices.shareSound);
    }

    // The picker's optional answers.
    struct ChooserChoices {
      Session::Choices share;
      std::optional<bool> remember;
    };

    ChooserChoices parseChooserChoices(std::string_view output) {
      const auto json = nlohmann::json::parse(firstLine(output), nullptr, false);
      const auto answer = [&json](const char* key) {
        const auto it = json.find(key);
        return it != json.end() && it->is_boolean() ? std::optional(it->get<bool>()) : std::nullopt;
      };
      return {.share = {.showPointer = answer("show_pointer"), .shareSound = answer("share_sound").value_or(false)},
              .remember = answer("remember")};
    }

    std::vector<Session::Selection>
    parseChooserSelections(const WaylandContext& wayland, std::string_view output, bool multiple) {
      const std::string line = firstLine(output);
      if (line.empty()) {
        return {};
      }

      std::vector<Session::Selection> selections;
      try {
        const auto json = nlohmann::json::parse(line);
        const auto values = json.value("selections", nlohmann::json::array());
        if (!values.is_array()) {
          return {};
        }
        for (const auto& value : values) {
          if (!value.is_object()) {
            continue;
          }
          const std::string kind = value.value("kind", "");
          if (kind == "monitor") {
            if (const OutputInfo* outputInfo = findOutput(wayland, value.value("output", ""))) {
              selections.push_back(selectionForOutput(*outputInfo));
            }
          } else if (kind == "window") {
            if (const ToplevelInfo* toplevel = findToplevelByIdentifier(wayland, value.value("identifier", ""))) {
              selections.push_back(selectionForToplevel(*toplevel));
            }
          }

          if (!multiple && !selections.empty()) {
            break;
          }
        }
      } catch (const std::exception& error) {
        std::fprintf(stderr, "screencast: chooser returned invalid JSON: %s\n", error.what());
      }

      return selections;
    }

  } // namespace

  void trustShell(std::string path) { trustedShells().push_back(std::move(path)); }

  struct ScreenCastPortal::Impl {
    struct DynamicGrant {
      uint64_t serial = 0;
      Session::DynamicMode mode = Session::DynamicMode::Manual;
      // What this app was given: a follow-up never takes another app's choice. Follow modes look their target up.
      std::optional<Session::Selection> target;
      std::chrono::steady_clock::time_point createdAt;
      bool shareSound = false;
    };

    struct PendingCapture {
      Session::Selection selection;
      std::unique_ptr<WaylandContext::CaptureSession> capture;
      CaptureConstraints constraints;
      bool hasConstraints = false;
      Session::DynamicMode dynamicMode = Session::DynamicMode::Static;
    };

    PollLoop& loop;
    sdbus::IConnection& connection;
    sdbus::IObject& object;
    SessionTable& sessions;
    Config config;
    WaylandContext& wayland;
    PipeWireContext& pipewire;
    ShareGrants shareGrants;
    ShareSound shareSound;
    std::map<std::string, DynamicGrant> dynamicGrants;
    ScreenCastCommand screenCastCommand;
    bool knowsCommand = false;
    std::optional<std::string> focusedWindow;
    std::optional<std::string> focusedOutput;
    std::function<void(bool)> activeChangedHandler;
    bool reportedActive = false;
    NameOwnerWatch shellWatch;

    static constexpr auto kDynamicGrantLifetime = std::chrono::seconds(2);

    Impl(
        PollLoop& loop, sdbus::IConnection& connection, sdbus::IObject& object, SessionTable& sessions,
        const Config& config, WaylandContext& wayland, PipeWireContext& pipewire
    )
        : loop(loop), connection(connection), object(object), sessions(sessions), config(config), wayland(wayland),
          pipewire(pipewire), shareGrants(connection), shareSound(pipewire.context()) {
      sessions.addClosedListener([this](Session&) {
        // A Start still choosing or starting captures ends with the session.
        for (const auto& operation : std::set(inflight)) {
          if (operation->session && operation->session->closed()) {
            operation->cancel();
          }
        }
        reportActive();
      });
      // The frontend closes the sessions of an app that leaves the bus; nobody else does it for the shell.
      shellWatch = NameOwnerWatch::changes(
          connection, busname::kShell, [this](const std::string&, const std::string& oldOwner, const std::string&) {
            for (const auto& [path, session] : std::map(this->sessions.sessions())) {
              if (!oldOwner.empty() && session->owner() == oldOwner) {
                session->close();
              }
            }
          }
      );
      object
          .addVTable(
              sdbus::registerMethod("CreateSession")
                  .implementedAs([this](
                                     PortalResponse&& result, const sdbus::ObjectPath& handle,
                                     const sdbus::ObjectPath& sessionHandle, const std::string& appId,
                                     const PortalResults& options
                                 ) {
                    (void)options;
                    createSession(std::move(result), std::string(handle), std::string(sessionHandle), appId);
                  })
                  .withInputParamNames("handle", "session_handle", "app_id", "options")
                  .withOutputParamNames("response", "results"),
              sdbus::registerMethod("SelectSources")
                  .implementedAs([this](
                                     PortalResponse&& result, const sdbus::ObjectPath& handle,
                                     const sdbus::ObjectPath& sessionHandle, const std::string& appId,
                                     const PortalResults& options
                                 ) {
                    (void)appId;
                    selectSources(std::move(result), std::string(handle), std::string(sessionHandle), options);
                  })
                  .withInputParamNames("handle", "session_handle", "app_id", "options")
                  .withOutputParamNames("response", "results"),
              sdbus::registerMethod("Start")
                  .implementedAs([this](
                                     PortalResponse&& result, const sdbus::ObjectPath& handle,
                                     const sdbus::ObjectPath& sessionHandle, const std::string& appId,
                                     const std::string& parentWindow, const PortalResults& options
                                 ) {
                    (void)appId;
                    (void)options;
                    start(std::move(result), std::string(handle), std::string(sessionHandle), parentWindow);
                  })
                  .withInputParamNames("handle", "session_handle", "app_id", "parent_window", "options")
                  .withOutputParamNames("response", "results"),
              sdbus::registerProperty("AvailableSourceTypes").withGetter([]() { return kAvailableSourceTypes; }),
              sdbus::registerProperty("AvailableCursorModes").withGetter([]() { return kAvailableCursorModes; }),
              sdbus::registerProperty("version").withGetter([]() { return uint32_t{4}; })
          )
          .forInterface(kInterface);
    }

    std::string sender() const { return object.getCurrentlyProcessedMessage().getSender(); }

    enum class Caller : uint8_t { Frontend, Shell };

    // The shell may cast a screen or window it names itself: the capture interface is where the user chose it. Every
    // other caller must be the frontend. Any program can take the shell's name while it is free, so its program counts
    // too.
    Caller requireCaller() {
      if (isNameOwner(connection, busname::kShell, sender())) {
        const std::string program = callerProgram(connection, sender());
        if (isShell(program)) {
          return Caller::Shell;
        }
        std::fprintf(
            stderr, "screencast: refused %s, which has the shell's bus name\n",
            program.empty() ? "an unknown program" : program.c_str()
        );
      }
      requirePortalFrontend(connection);
      return Caller::Frontend;
    }

    void reportActive(bool force = false) {
      const bool active =
          std::ranges::any_of(sessions.sessions(), [](const auto& entry) { return entry.second->hasDynamicStreams(); });
      if (!force && active == reportedActive) {
        return;
      }
      reportedActive = active;
      if (activeChangedHandler) {
        activeChangedHandler(active);
      }
    }

    void createSession(
        PortalResponse&& result, const std::string& handle, const std::string& sessionPath, const std::string& appId
    ) {
      requireCaller();
      auto request = std::make_shared<Request>(connection, handle, []() {});
      const bool created = sessions.create(sessionPath, appId, sender()) != nullptr;
      result.returnResults(uint32_t{created ? 0U : 2U}, PortalResults{});
      DeferredCall::callLater([request = std::move(request)]() mutable { request.reset(); });
    }

    void selectSources(
        PortalResponse&& result, const std::string& handle, const std::string& sessionPath, const PortalResults& options
    ) {
      requireCaller();
      auto request = std::make_shared<Request>(connection, handle, []() {});
      const auto session = sessions.find(sessionPath, sender());
      if (!session) {
        result.returnResults(uint32_t{2}, PortalResults{});
        DeferredCall::callLater([request = std::move(request)]() mutable { request.reset(); });
        return;
      }

      const uint32_t types = optionValue<uint32_t>(options, "types").value_or(kSourceMonitor);
      const bool multiple = optionValue<bool>(options, "multiple").value_or(false);
      const uint32_t cursorMode = optionValue<uint32_t>(options, "cursor_mode").value_or(kCursorHidden);
      if (cursorMode != kCursorHidden && cursorMode != kCursorEmbedded && cursorMode != kCursorMetadata) {
        std::fprintf(stderr, "screencast: unsupported cursor mode %u\n", cursorMode);
        session->closeByBackend();
        result.returnResults(uint32_t{2}, PortalResults{});
        DeferredCall::callLater([request = std::move(request)]() mutable { request.reset(); });
        return;
      }
      const uint32_t persistMode = optionValue<uint32_t>(options, "persist_mode").value_or(0);
      RestoredShare restored = parseRestoreData(options);
      session->setSelectionOptions(types, multiple, cursorMode, persistMode, std::move(restored.selections));
      session->setRestoreChoices(restored.choices);

      result.returnResults(uint32_t{0}, PortalResults{});
      DeferredCall::callLater([request = std::move(request)]() mutable { request.reset(); });
    }

    struct StartOperation : public std::enable_shared_from_this<StartOperation> {
      Impl& portal;
      StartReply reply;
      std::shared_ptr<Request> request;
      std::shared_ptr<AsyncProcess> process;
      std::shared_ptr<Session> session;
      std::vector<PendingCapture> pending;
      Timer timeoutTimer;
      bool done = false;
      std::optional<Session::DynamicMode> waitingMode;
      std::optional<Session::DynamicMode> requestedDynamicMode;
      std::optional<std::chrono::steady_clock::time_point> grantedAt; // of the choice this share follows, if any
      uint64_t screenCastSerial = 0;
      CaptureCursorMode captureCursorMode = CaptureCursorMode::Hidden;
      std::string parentWindow;
      // The app's remembered share: used at once, or the picker's first switch positions when its source is gone.
      enum class Remembered { None, Unavailable } remembered = Remembered::None;
      Session::Choices rememberedChoices;
      bool saveShare = false;
      Caller caller = Caller::Frontend;

      StartOperation(Impl& portal, StartReply reply, std::shared_ptr<Session> session)
          : portal(portal), reply(std::move(reply)), session(std::move(session)) {}

      // An empty handle leaves the Request to the caller (RemoteDesktop.Start owns it and calls cancel()).
      void start(const std::string& handle) {
        if (!handle.empty()) {
          attachRequest(handle);
        }
        const auto restored = resolveRestoreSelections(
            portal.wayland, session->restoreSelections(), session->multiple(), session->sourceTypes()
        );
        if (caller == Caller::Shell) {
          // The shell gets the source it named or an error: no picker, no remembered share, and a fixed target that the
          // screen-cast actions do not move to another window.
          if (restored.empty()) {
            std::fprintf(stderr, "screencast: the source the shell named is gone\n");
          }
          startResolvedCaptures(restored, Session::DynamicMode::Static);
          return;
        }
        if (!restored.empty()) {
          applyChoices(*session, session->restoreChoices());
          startCaptures(restored);
          return;
        }
        if (joinShare()) {
          return;
        }
        if (!ownsShare() || session->appId().empty()) {
          runChooser();
          return;
        }
        portal.shareGrants.load(session->appId(), [weak = weak_from_this()](std::optional<sdbus::Variant> data) {
          if (const auto self = weak.lock(); self && !self->done) {
            self->startRemembered(data);
          }
        });
      }

      // RemoteDesktop asks for, remembers and restores its own sessions.
      bool ownsShare() const { return request != nullptr; }

      void startRemembered(const std::optional<sdbus::Variant>& data) {
        if (data) {
          const RestoredShare share = parseRestoreData({{"restore_data", *data}});
          auto selections =
              resolveRestoreSelections(portal.wayland, share.selections, session->multiple(), session->sourceTypes());
          if (!selections.empty()) {
            applyChoices(*session, share.choices);
            startCaptures(std::move(selections));
            return;
          }
          remembered = Remembered::Unavailable;
          rememberedChoices = share.choices;
        }
        runChooser();
      }

      struct JoinedShare {
        Session::DynamicMode mode = Session::DynamicMode::Manual;
        std::optional<Session::Selection> target;
        bool shareSound = false;
        std::optional<std::chrono::steady_clock::time_point> givenAt; // when the user chose it; none: they are choosing
      };

      // The share this app was given just now, or is starting now. A share that merely still runs is no consent for
      // another one.
      std::optional<JoinedShare> joinedShare() const {
        if (session->appId().empty()) {
          return std::nullopt;
        }
        if (const DynamicGrant* grant = portal.recentGrant(session->appId())) {
          return JoinedShare{
              .mode = grant->mode, .target = grant->target, .shareSound = grant->shareSound, .givenAt = grant->createdAt
          };
        }
        const auto operation = std::ranges::find_if(portal.inflight, [this](const auto& candidate) {
          return candidate.get() != this
              && candidate->requestedDynamicMode.has_value()
              && candidate->session->appId() == session->appId();
        });
        if (operation == portal.inflight.end()) {
          return std::nullopt;
        }
        const Session& other = *(*operation)->session;
        return JoinedShare{
            .mode = *(*operation)->requestedDynamicMode,
            .target = other.selections().empty() ? std::nullopt : std::optional(other.selections().front()),
            .shareSound = other.shareSound(),
            .givenAt = (*operation)->grantedAt
        };
      }

      // False when the user has to pick: nothing to join, or its source is gone.
      bool joinShare() {
        const auto joined = joinedShare();
        if (!joined) {
          return false;
        }
        std::optional<Session::Selection> target;
        if (joined->mode == Session::DynamicMode::Manual) {
          if (joined->target) {
            target = resolveSelection(portal.wayland, *joined->target);
          }
          if (!target) {
            return false;
          }
        } else {
          target = portal.followTarget(joined->mode);
        }
        session->setShareSound(joined->shareSound);
        grantedAt = joined->givenAt; // a follow-up does not start the two seconds again
        if (target) {
          startDynamic(std::move(*target), joined->mode);
        } else {
          waitingMode = joined->mode;
          screenCastSerial = portal.screenCastCommand.serial;
        }
        return true;
      }

      void attachRequest(const std::string& handle) {
        std::weak_ptr<StartOperation> weak = shared_from_this();
        request = std::make_shared<Request>(
            portal.connection, handle,
            [weak]() {
              if (auto op = weak.lock()) {
                op->cancel();
              }
            },
            session->owner()
        );
      }

      void deferRequestDestroy() {
        if (!request) {
          return;
        }
        auto doomed = std::move(request);
        DeferredCall::callLater([doomed = std::move(doomed)]() mutable { doomed.reset(); });
      }

      void finish(uint32_t response, PortalResults results = {}) {
        if (done) {
          return;
        }
        done = true;
        timeoutTimer.stop();
        if (response != 0 && session) {
          session->clearStreams();
        }
        portal.reportActive();
        reply(response, std::move(results));
        deferRequestDestroy();
        process.reset();
        pending.clear();
        // Prevent erase from destroying `this` while we're in finish().
        auto prevent = shared_from_this();
        portal.inflight.erase(prevent);
      }

      void cancel() {
        if (done) {
          return;
        }
        if (process) {
          process->terminate();
        }
        if (session) {
          session->clearStreams();
        }
        finish(1, {});
      }

      void runChooser() {
        if (portal.config.screencast.chooserCmd.empty()) {
          std::fprintf(stderr, "screencast: no chooser command configured; cancelling\n");
          finish(1, {});
          return;
        }

        auto self = shared_from_this();
        const uint32_t cursor = session->cursorMode();
        std::string input = portal.wayland.buildChooserJson(
            session->sourceTypes(), session->multiple(),
            {.appId = session->appId(),
             .parentWindow = parentWindow,
             .cursorMode = cursor == kCursorEmbedded ? "embedded" : cursor == kCursorMetadata ? "metadata" : "hidden",
             .canRemember = ownsShare() && (!session->appId().empty() || session->persistMode() == 2),
             .remember = remembered == Remembered::Unavailable,
             .canShareSound = ownsShare() && !session->appId().empty(),
             .shareSound = rememberedChoices.shareSound}
        );
        input.push_back('\n');
        process = AsyncProcess::start(
            portal.loop, portal.config.screencast.chooserCmd, std::move(input), [self](ProcessResult child) {
              if (self->done) {
                return;
              }
              if (child.commandNotFound()) {
                // No chooser means no consent: never share a screen the user did not pick.
                std::fprintf(
                    stderr, "screencast: chooser command not found (%s); cancelling\n",
                    self->portal.config.screencast.chooserCmd.c_str()
                );
                self->finish(1, {});
                return;
              }
              if (!child.success()) {
                std::fprintf(
                    stderr, "screencast: chooser exited unsuccessfully (status=%d, signal=%d)\n", child.exitStatus,
                    child.termSignal
                );
                self->finish(1, {});
                return;
              }

              auto selections = parseChooserSelections(self->portal.wayland, child.output, self->session->multiple());
              if (selections.empty()) {
                // Not its output: that names windows.
                std::fprintf(
                    stderr, "screencast: chooser returned no valid selections (%zu bytes)\n", child.output.size()
                );
                self->finish(1, {});
                return;
              }
              const ChooserChoices choices = parseChooserChoices(child.output);
              applyChoices(*self->session, choices.share);
              self->saveShare = choices.remember == true;
              if (choices.remember == false) {
                // While the app runs it may restart the share it was just given; only a lasting token needs Remember.
                if (self->session->persistMode() == 2) {
                  self->session->setPersistMode(0);
                }
                if (self->remembered == Remembered::Unavailable) {
                  self->portal.shareGrants.forget(self->session->appId());
                }
              }
              self->startCaptures(std::move(selections));
            }
        );
      }

      void startCaptures(std::vector<Session::Selection> selections) {
        if (selections.empty()) {
          finish(1, {});
          return;
        }
        if (!session->multiple() && selections.size() > 1) {
          selections.resize(1);
        }
        if (selections.size() == 1) {
          startDynamic(std::move(selections.front()), Session::DynamicMode::Manual);
          return;
        }
        startResolvedCaptures(std::move(selections), Session::DynamicMode::Static);
      }

      void startDynamic(Session::Selection target, Session::DynamicMode mode) {
        session->setSelections({target});
        startResolvedCaptures({std::move(target)}, mode);
      }

      void startResolvedCaptures(std::vector<Session::Selection> selections, Session::DynamicMode mode) {
        if (selections.empty()) {
          finish(2, {});
          return;
        }
        if (mode == Session::DynamicMode::Static) {
          session->setSelections(selections);
        } else {
          requestedDynamicMode = mode;
          if (session->selections().empty()) {
            session->setSelections({selections.front()});
          }
        }

        pending.clear();
        pending.reserve(selections.size());
        auto self = shared_from_this();
        std::weak_ptr<StartOperation> weakSelf = self;
        captureCursorMode = CaptureCursorMode::Hidden;
        if (session->cursorMode() == kCursorEmbedded) {
          captureCursorMode = CaptureCursorMode::Embedded;
        } else if (session->cursorMode() == kCursorMetadata) {
          if (portal.pipewire.supportsCursorMetadata()) {
            captureCursorMode = CaptureCursorMode::Metadata;
          } else {
            // Do not silently burn the cursor into the image when the caller
            // requested a separate metadata stream.  Hidden is the only
            // degradation that keeps the captured pixels cursor-free.
            std::fprintf(stderr, "screencast: PipeWire 1.4.8 is required for cursor metadata; hiding cursor\n");
          }
        }

        for (const Session::Selection& selection : selections) {
          const size_t index = pending.size();
          pending.push_back(PendingCapture{selection, nullptr, {}, false, mode});
          ConstraintsCallback callback = [weakSelf, index](const CaptureConstraints& constraints) {
            auto self = weakSelf.lock();
            if (!self || self->done) {
              return;
            }
            self->constraintsReady(index, constraints);
          };

          if (selection.kind == Session::SourceKind::Monitor) {
            pending[index].capture =
                portal.wayland.createOutputCapture(selection.output, captureCursorMode, std::move(callback));
          } else {
            pending[index].capture =
                portal.wayland.createToplevelCapture(selection.identifier, captureCursorMode, std::move(callback));
          }

          if (!pending[index].capture) {
            std::fprintf(
                stderr, "screencast: unable to create capture for %s\n",
                selection.kind == Session::SourceKind::Monitor ? selection.output.c_str() : selection.identifier.c_str()
            );
            finish(2, {});
            return;
          }
        }

        timeoutTimer.start(std::chrono::seconds(5), [weakSelf]() {
          auto self = weakSelf.lock();
          if (!self || self->done) {
            return;
          }
          self->timeoutTimer.stop();
          std::fprintf(stderr, "screencast: timed out waiting for capture constraints\n");
          self->finish(2, {});
        });
        maybeCompleteCaptures();
      }

      void screenCastCommandChanged(
          const ScreenCastCommand& command, Session::DynamicMode mode,
          const std::optional<Session::Selection>& selection
      ) {
        if (done || !waitingMode || command.serial <= screenCastSerial) {
          return;
        }
        screenCastSerial = command.serial;
        if (command.kind == ScreenCastCommand::Kind::Clear) {
          waitingMode = Session::DynamicMode::Manual;
          return;
        }
        if (command.kind == ScreenCastCommand::Kind::FollowStop) {
          waitingMode = Session::DynamicMode::Manual;
          return;
        }
        if (!selection) {
          waitingMode = mode;
          return;
        }
        waitingMode.reset();
        startResolvedCaptures({*selection}, mode);
      }

      void followTargetChanged(Session::DynamicMode mode, const std::optional<Session::Selection>& target) {
        if (done || waitingMode != mode || !target) {
          return;
        }
        waitingMode.reset();
        startResolvedCaptures({*target}, mode);
      }

      void constraintsReady(size_t index, const CaptureConstraints& constraints) {
        if (done || index >= pending.size()) {
          return;
        }
        pending[index].constraints = constraints;
        pending[index].hasConstraints = true;
        maybeCompleteCaptures();
      }

      void maybeCompleteCaptures() {
        if (done || pending.empty()) {
          return;
        }
        for (const PendingCapture& item : pending) {
          if (!item.capture || !item.hasConstraints) {
            return;
          }
        }

        timeoutTimer.stop();

        for (PendingCapture& item : pending) {
          const uint32_t width = item.constraints.bufferWidth;
          const uint32_t height = item.constraints.bufferHeight;
          if (width == 0 || height == 0) {
            std::fprintf(stderr, "screencast: capture reported empty buffer size\n");
            finish(2, {});
            return;
          }

          auto stream = portal.pipewire.createStream(
              width, height, item.constraints, static_cast<uint32_t>(std::max(0, portal.config.screencast.maxFps)),
              item.capture->hasCursorMetadata()
          );
          if (!stream) {
            std::fprintf(stderr, "screencast: unable to create PipeWire stream\n");
            finish(2, {});
            return;
          }

          // Clear constraintsCb before transfer to break the reference cycle
          // (callback may hold a weak_ptr whose closure captured other state).
          item.capture->constraintsCb = nullptr;

          const std::string sessionPath = session->path();
          Impl* portalPtr = &portal;
          if (!session->addStream(
                  portal.wayland, std::move(item.capture), std::move(stream), item.constraints,
                  item.selection, captureCursorMode,
                  static_cast<uint32_t>(std::max(0, portal.config.screencast.maxFps)), item.dynamicMode,
                  [portalPtr, sessionPath]() {
                    if (const auto session = portalPtr->sessions.find(sessionPath)) {
                      session->closeByBackend();
                    }
                  }
              )) {
            finish(2, {});
            return;
          }
        }

        std::weak_ptr<StartOperation> weakSelf = shared_from_this();
        timeoutTimer.start(std::chrono::seconds(5), [weakSelf]() {
          if (const auto self = weakSelf.lock(); self && !self->done) {
            std::fprintf(stderr, "screencast: timed out waiting for PipeWire\n");
            self->finish(2, {});
          }
        });
        session->whenNodesKnown([weakSelf]() {
          if (const auto self = weakSelf.lock(); self && !self->done) {
            self->share();
          }
        });
      }

      // The streams exist in PipeWire: the app may have them.
      void share() {
        if (session->shareSound()) {
          session->setSound([&sound = portal.shareSound, appId = session->appId()]() { return sound.hold(appId); });
        }
        if (saveShare && !session->appId().empty()) {
          portal.shareGrants.save(session->appId(), session->restoreDataVariant());
        }
        finish(0, buildResults());
      }

      PortalResults buildResults() {
        PortalResults results;
        std::vector<StreamTuple> streams;
        for (const Session::StreamResult& stream : session->streamResults()) {
          PortalResults properties;
          properties.emplace("size", sdbus::Variant{sdbus::Struct<int32_t, int32_t>{stream.width, stream.height}});
          properties.emplace("source_type", sdbus::Variant{stream.sourceType});
          if (stream.sourceType == kSourceMonitor) {
            properties.emplace("position", sdbus::Variant{sdbus::Struct<int32_t, int32_t>{stream.x, stream.y}});
          }
          if (!stream.mappingId.empty()) {
            properties.emplace("mapping_id", sdbus::Variant{stream.mappingId});
          }
          streams.emplace_back(stream.nodeId, std::move(properties));
        }
        results.emplace("streams", sdbus::Variant{streams});

        if (session->persistMode() > 0) {
          results.emplace("persist_mode", sdbus::Variant{session->persistMode()});
          results.emplace("restore_data", session->restoreDataVariant());
        }
        if (session->hasDynamicStreams()) {
          if (const auto mode = session->dynamicMode()) {
            const auto& chosen = session->selections();
            portal.rememberDynamicGrant(
                session->appId(), *mode, chosen.empty() ? std::nullopt : std::optional(chosen.front()),
                session->shareSound(), grantedAt
            );
          }
        }

        return results;
      }
    };

    std::set<std::shared_ptr<StartOperation>> inflight;

    void rememberDynamicGrant(
        const std::string& appId, Session::DynamicMode mode, std::optional<Session::Selection> target, bool sound,
        std::optional<std::chrono::steady_clock::time_point> givenAt
    ) {
      if (appId.empty() || mode == Session::DynamicMode::Static) {
        return;
      }
      dynamicGrants[appId] = DynamicGrant{
          screenCastCommand.serial, mode, std::move(target), givenAt.value_or(std::chrono::steady_clock::now()), sound
      };
    }

    const DynamicGrant* recentGrant(const std::string& appId) {
      const auto grant = dynamicGrants.find(appId);
      if (grant == dynamicGrants.end()) {
        return nullptr;
      }
      const auto now = std::chrono::steady_clock::now();
      if (grant->second.serial != screenCastCommand.serial || now - grant->second.createdAt > kDynamicGrantLifetime) {
        dynamicGrants.erase(grant);
        return nullptr;
      }
      return &grant->second;
    }

    // The focused window or screen of a follow mode; none for Manual, whose target belongs to one share.
    std::optional<Session::Selection> followTarget(Session::DynamicMode mode) const {
      if (mode == Session::DynamicMode::FollowWindow && focusedWindow) {
        if (const ToplevelInfo* toplevel = findToplevelByIdentifier(wayland, *focusedWindow)) {
          return selectionForToplevel(*toplevel);
        }
      }
      if (mode == Session::DynamicMode::FollowOutput && focusedOutput) {
        if (const OutputInfo* output = findOutput(wayland, *focusedOutput)) {
          return selectionForOutput(*output);
        }
      }
      return std::nullopt;
    }

    void setScreenCastCommand(const ScreenCastCommand& command) {
      if (!std::exchange(knowsCommand, true)) {
        // What the compositor did last before this portal joined it, maybe for a share of long ago.
        screenCastCommand = command;
        return;
      }
      if (command.serial <= screenCastCommand.serial) {
        return;
      }
      screenCastCommand = command;

      Session::DynamicMode mode = Session::DynamicMode::Manual;
      std::optional<Session::Selection> selection;
      if (command.kind == ScreenCastCommand::Kind::Window) {
        if (const ToplevelInfo* toplevel = findToplevelByIdentifier(wayland, command.value)) {
          selection = selectionForToplevel(*toplevel);
        }
      } else if (command.kind == ScreenCastCommand::Kind::Output) {
        if (const OutputInfo* output = findOutput(wayland, command.value)) {
          selection = selectionForOutput(*output);
        }
      } else if (command.kind == ScreenCastCommand::Kind::FollowWindow) {
        mode = Session::DynamicMode::FollowWindow;
        selection = followTarget(mode);
      } else if (command.kind == ScreenCastCommand::Kind::FollowOutput) {
        mode = Session::DynamicMode::FollowOutput;
        selection = followTarget(mode);
      }

      for (const auto& [path, session] : sessions.sessions()) {
        (void)path;
        if (command.kind == ScreenCastCommand::Kind::FollowStop) {
          const auto followed = session->dynamicMode();
          if (followed && *followed != Session::DynamicMode::Manual) {
            session->setDynamicMode(Session::DynamicMode::Manual);
            rememberDynamicGrant(
                session->appId(), Session::DynamicMode::Manual, followTarget(*followed), session->shareSound(),
                std::nullopt
            );
          }
          continue;
        }
        session->setDynamicMode(mode);
        session->setDynamicTarget(selection);
        if (selection && session->hasDynamicStreams()) {
          rememberDynamicGrant(session->appId(), mode, selection, session->shareSound(), std::nullopt);
        }
      }
      const auto operations = inflight;
      for (const auto& operation : operations) {
        operation->screenCastCommandChanged(command, mode, selection);
      }
    }

    void setFocusedWindow(const std::optional<std::string>& identifier) {
      if (focusedWindow == identifier) {
        return;
      }
      focusedWindow = identifier;
      const auto target = followTarget(Session::DynamicMode::FollowWindow);
      for (const auto& [path, session] : sessions.sessions()) {
        (void)path;
        session->setFollowTarget(Session::DynamicMode::FollowWindow, target);
      }
      const auto operations = inflight;
      for (const auto& operation : operations) {
        operation->followTargetChanged(Session::DynamicMode::FollowWindow, target);
      }
    }

    void setFocusedOutput(const std::optional<std::string>& output) {
      if (focusedOutput == output) {
        return;
      }
      focusedOutput = output;
      const auto target = followTarget(Session::DynamicMode::FollowOutput);
      for (const auto& [path, session] : sessions.sessions()) {
        (void)path;
        session->setFollowTarget(Session::DynamicMode::FollowOutput, target);
      }
      const auto operations = inflight;
      for (const auto& operation : operations) {
        operation->followTargetChanged(Session::DynamicMode::FollowOutput, target);
      }
    }

    void start(
        PortalResponse&& result, const std::string& handle, const std::string& sessionPath,
        const std::string& parentWindow
    ) {
      const Caller caller = requireCaller();
      const auto session = sessions.find(sessionPath, sender());
      if (!session || !session->beginStart()) {
        auto request = std::make_shared<Request>(connection, handle, []() {});
        result.returnResults(uint32_t{2}, PortalResults{});
        DeferredCall::callLater([request = std::move(request)]() mutable { request.reset(); });
        return;
      }

      auto op = std::make_shared<StartOperation>(
          *this,
          [result = std::move(result)](uint32_t response, PortalResults results) mutable {
            result.returnResults(response, results);
          },
          session
      );
      op->parentWindow = parentWindow;
      op->caller = caller;
      inflight.insert(op);
      op->start(handle);
    }

    std::function<void()> startSources(
        const std::shared_ptr<Session>& session, const std::string& parentWindow, StartReply reply
    ) {
      auto op = std::make_shared<StartOperation>(*this, std::move(reply), session);
      op->parentWindow = parentWindow;
      inflight.insert(op);
      op->start({});
      return [weak = std::weak_ptr(op)]() {
        if (const auto op = weak.lock()) {
          op->cancel();
        }
      };
    }
  };

  ScreenCastPortal::ScreenCastPortal(
      PollLoop& loop, sdbus::IConnection& connection, sdbus::IObject& object, SessionTable& sessions, const Config& config,
      WaylandContext& wayland, PipeWireContext& pipewire
  )
      : m_impl(std::make_unique<Impl>(loop, connection, object, sessions, config, wayland, pipewire)) {}

  ScreenCastPortal::~ScreenCastPortal() = default;

  std::vector<Session::Selection> restoreSelections(const sdbus::Variant& data) {
    return parseRestoreData({{"restore_data", data}}).selections;
  }

  void ScreenCastPortal::onConfigChanged(const Config&, const Config& newCfg) { m_impl->config = newCfg; }

  void ScreenCastPortal::onScreenCastCommand(const ScreenCastCommand& command) {
    m_impl->setScreenCastCommand(command);
  }

  void ScreenCastPortal::onFocusedWindowChanged(const std::optional<std::string>& identifier) {
    m_impl->setFocusedWindow(identifier);
  }

  void ScreenCastPortal::onFocusedOutputChanged(const std::optional<std::string>& output) {
    m_impl->setFocusedOutput(output);
  }

  std::function<void()> ScreenCastPortal::startSources(
      const std::shared_ptr<Session>& session, const std::string& parentWindow, StartReply reply
  ) {
    return m_impl->startSources(session, parentWindow, std::move(reply));
  }

  void ScreenCastPortal::setActiveChangedHandler(std::function<void(bool)> handler) {
    m_impl->activeChangedHandler = std::move(handler);
    m_impl->reportActive(true);
  }

} // namespace xdpu
