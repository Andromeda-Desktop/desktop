#include "preview_service.h"

#include "core/log.h"

#include <utility>

namespace preview {

  namespace {
    constexpr Logger kLog("preview-dbus");
    const sdbus::ServiceName kBusName{"org.gnome.NautilusPreviewer"};
    const sdbus::ObjectPath kObjectPath{"/org/gnome/NautilusPreviewer"};
    const sdbus::InterfaceName kPreview{"dev.andromeda.Preview1"};
    const sdbus::InterfaceName kInterface{"org.gnome.NautilusPreviewer2"};
  } // namespace

  PreviewService::PreviewService(sdbus::IConnection& connection, Handlers handlers)
      : m_connection(connection), m_handlers(std::move(handlers)) {}

  PreviewService::~PreviewService() {
    m_object.reset();
    try {
      m_connection.releaseName(kBusName);
    } catch (const sdbus::Error&) {
    }
  }

  bool PreviewService::start() {
    try {
      m_object = sdbus::createObject(m_connection, kObjectPath);
      m_object
          ->addVTable(
              sdbus::registerMethod("ShowFile")
                  .withInputParamNames("uri", "window_handle", "close_if_already_visible")
                  .implementedAs([this](const std::string& uri, const std::string& handle, bool closeIfShown) {
                    show({.sender = sender(), .legacyHandle = handle}, uri, handle, closeIfShown, 0, 0);
                  }),
              sdbus::registerMethod("Close").implementedAs([this] { close(0, 0); }),
              sdbus::registerSignal("SelectionEvent").withParameters<std::int32_t>("direction")
          )
          .forInterface(kInterface);
      m_object->addVTable(
          sdbus::registerMethod("ShowFileAt")
              .withInputParamNames("uri", "window_handle", "close_if_already_visible", "index", "total")
              .implementedAs([this](const std::string& uri, const std::string& handle, bool toggle,
                                    std::uint32_t index, std::uint32_t total) {
                show({.sender = sender(), .legacyHandle = handle}, uri, handle, toggle, index, total);
              }),
          sdbus::registerSignal("Closed"),
          sdbus::registerMethod("ShowFileFor")
              .withInputParamNames("uri", "window_handle", "toggle", "index", "total", "requester", "serial", "previous")
              .implementedAs([this](const std::string& uri, const std::string& handle, bool toggle,
                                    std::uint32_t index, std::uint32_t total,
                                    std::uint64_t requester, std::uint64_t serial, std::uint64_t previous) {
                if (requester == 0 || serial == 0) {
                  throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.DBus.Error.InvalidArgs"},
                                    "requester and serial must be nonzero");
                }
                show({.sender = sender(), .requester = requester, .serial = serial},
                     uri, handle, toggle, index, total, previous);
              }),
          sdbus::registerMethod("CloseFor")
              .withInputParamNames("requester", "serial")
              .implementedAs([this](std::uint64_t requester, std::uint64_t serial) {
                if (requester != 0 && serial != 0) {
                  close(requester, serial);
                }
              }),
          sdbus::registerSignal("ClosedFor").withParameters<std::uint64_t, std::uint64_t>("requester", "serial"),
          sdbus::registerSignal("SelectionEventFor")
              .withParameters<std::uint64_t, std::uint64_t, std::int32_t>("requester", "serial", "direction")
      ).forInterface(kPreview);
      m_connection.requestName(kBusName);
    } catch (const sdbus::Error& e) {
      kLog.warn("cannot own {}: {}", std::string{kBusName}, e.getMessage());
      m_object.reset();
      return false;
    }
    return true;
  }

  bool PreviewService::Request::sameRequester(const Request& other) const noexcept {
    return sender == other.sender && requester == other.requester
        && (requester != 0 || legacyHandle == other.legacyHandle);
  }

  std::string PreviewService::sender() const {
    const char* from = m_connection.getCurrentlyProcessedMessage().getSender();
    return from != nullptr ? from : "";
  }

  void PreviewService::show(Request request, const std::string& uri, const std::string& handle, bool toggle,
                            std::uint32_t index, std::uint32_t total, std::uint64_t previous) {
    const auto path = m_handlers.localPath(uri);
    if (path.empty() || request.sender.empty()) {
      // Keep the old no-op for non-local legacy requests. A scoped client can clear its pending state.
      if (request.requester != 0 && !request.sender.empty()) {
        throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.DBus.Error.InvalidArgs"}, "expected a local file URI");
      }
      return;
    }

    const bool sameRequester = m_active && m_active->sameRequester(request);
    if (previous != 0 && (!sameRequester || previous != m_active->serial)) {
      throw sdbus::Error(sdbus::Error::Name{"dev.andromeda.Preview1.StaleRequest"}, "selection request was replaced");
    }
    if (m_active && !sameRequester) {
      notifyClosed(*m_active);
    }
    // Set before invoking the window: a same-file toggle or failed surface creation can close it synchronously.
    m_active = std::move(request);
    m_handlers.showFile(path, handle, toggle && sameRequester, index, total);
  }

  void PreviewService::close(std::uint64_t requester, std::uint64_t serial) {
    if (m_active && m_active->requester == requester && m_active->serial == serial
        && m_active->sender == sender()) {
      m_handlers.close();
    }
  }

  void PreviewService::notifyClosed(const Request& request) {
    if (!m_object) {
      return;
    }
    try {
      auto signal = m_object->createSignal(kPreview,
          sdbus::SignalName{request.requester == 0 ? "Closed" : "ClosedFor"});
      signal.setDestination(request.sender);
      if (request.requester != 0) {
        signal << request.requester << request.serial;
      }
      m_object->emitSignal(signal);
    } catch (const sdbus::Error& e) {
      kLog.debug("preview close signal not delivered: {}", e.what());
    }
  }

  void PreviewService::emitClosed() {
    if (auto request = std::exchange(m_active, std::nullopt)) {
      notifyClosed(*request);
    }
  }

  void PreviewService::emitSelectionEvent(std::int32_t direction) {
    if (!m_active || !m_object) {
      return;
    }
    const Request& request = *m_active;
    auto signal = request.requester == 0
        ? m_object->createSignal(kInterface, sdbus::SignalName{"SelectionEvent"})
        : m_object->createSignal(kPreview, sdbus::SignalName{"SelectionEventFor"});
    signal.setDestination(request.sender);
    if (request.requester != 0) {
      signal << request.requester << request.serial;
    }
    signal << direction;
    m_object->emitSignal(signal);
  }

} // namespace preview
