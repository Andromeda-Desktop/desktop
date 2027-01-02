#include "wayland/drag_and_drop.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "wayland/file_transfer.h"
#include "wayland/pipe_io.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <wayland-client.h>

namespace {
  constexpr Logger kLog("dnd");
  constexpr std::uint32_t kUnset = 0xffffffffU;
  constexpr auto kDropDeadline = std::chrono::seconds(30);
  // set_actions and finish are wl_data_device_manager v3.
  bool v3(void* proxy) { return wl_proxy_get_version(static_cast<wl_proxy*>(proxy)) >= 3; }

  DragAndDrop* self(void* data) { return static_cast<DragAndDrop*>(data); }

  const wl_data_source_listener kSourceListener = {
      .target = [](void*, wl_data_source*, const char*) {},
      .send = [](void* data, wl_data_source*, const char* mime, int32_t fd) { self(data)->onSourceSend(mime, fd); },
      .cancelled = [](void* data, wl_data_source*) { self(data)->onSourceDone(false); },
      .dnd_drop_performed = [](void* data, wl_data_source*) { self(data)->onSourcePerformed(); },
      .dnd_finished = [](void* data, wl_data_source*) { self(data)->onSourceDone(true); },
      .action = [](void* data, wl_data_source*, uint32_t action) { self(data)->onSourceAction(action); },
  };

  const wl_data_source_listener kSelectionListener = {
      .target = [](void*, wl_data_source*, const char*) {},
      .send = [](void* data, wl_data_source*, const char* mime, int32_t fd) { self(data)->onSelectionSend(mime, fd); },
      .cancelled = [](void* data, wl_data_source*) { self(data)->onSelectionCancelled(); },
      .dnd_drop_performed = [](void*, wl_data_source*) {},
      .dnd_finished = [](void*, wl_data_source*) {},
      .action = [](void*, wl_data_source*, uint32_t) {},
  };

  const wl_data_offer_listener kOfferListener = {
      .offer = [](void* data, wl_data_offer* offer, const char* mime) { self(data)->onOfferMime(offer, mime); },
      .source_actions = [](void*, wl_data_offer*, uint32_t) {},
      .action =
          [](void* data, wl_data_offer* offer, uint32_t action) { self(data)->onOfferAction(offer, action); },
  };

  const wl_data_device_listener kDeviceListener = {
      .data_offer = [](void* data, wl_data_device*, wl_data_offer* offer) { self(data)->onDataOffer(offer); },
      .enter =
          [](void* data, wl_data_device*, uint32_t serial, wl_surface* surface, wl_fixed_t x, wl_fixed_t y,
             wl_data_offer* offer) {
            self(data)->onEnter(serial, surface, static_cast<float>(wl_fixed_to_double(x)),
                                static_cast<float>(wl_fixed_to_double(y)), offer);
          },
      .leave = [](void* data, wl_data_device*) { self(data)->onLeave(); },
      .motion =
          [](void* data, wl_data_device*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
            self(data)->onMotion(static_cast<float>(wl_fixed_to_double(x)), static_cast<float>(wl_fixed_to_double(y)));
          },
      .drop = [](void* data, wl_data_device*) { self(data)->onDrop(); },
      .selection = [](void* data, wl_data_device*, wl_data_offer* offer) { self(data)->onSelection(offer); },
  };

} // namespace

std::unique_ptr<DragAndDrop> DragAndDrop::create(WaylandConnection& connection, wl_data_device_manager* manager) {
  return std::unique_ptr<DragAndDrop>(new DragAndDrop(connection, manager));
}

DragAndDrop::DragAndDrop(WaylandConnection& connection, wl_data_device_manager* manager)
    : m_connection(connection), m_manager(manager) {
  m_device = wl_data_device_manager_get_data_device(manager, connection.seat());
  wl_data_device_add_listener(m_device, &kDeviceListener, this);
}

DragAndDrop::~DragAndDrop() {
  *m_alive = false;
  if (m_source != nullptr) {
    wl_data_source_destroy(m_source);
  }
  if (m_selectionSource != nullptr) {
    wl_data_source_destroy(m_selectionSource);
  }
  for (auto& [offer, mimes] : m_offers) {
    wl_data_offer_destroy(offer);
  }
  if (m_device != nullptr) {
    wl_data_device_release(m_device);
  }
}

namespace {
  void offerFiles(std::vector<std::string>& mimes) {
    if (std::ranges::contains(mimes, uri::kUriListMime) && !std::ranges::contains(mimes, file_transfer::kMime)) {
      mimes.emplace_back(file_transfer::kMime);
    }
  }
}

bool DragAndDrop::startDrag(wl_surface* origin, std::uint32_t serial, Drag drag) {
  if (m_source != nullptr) {
    onSourceDone(false);
  }
  m_drag = std::move(drag);
  offerFiles(m_drag.mimeTypes);
  m_sourceAction = None;
  m_performed = false;
  m_source = wl_data_device_manager_create_data_source(m_manager);
  wl_data_source_add_listener(m_source, &kSourceListener, this);
  for (const std::string& mime : m_drag.mimeTypes) {
    wl_data_source_offer(m_source, mime.c_str());
  }
  if (v3(m_source)) {
    wl_data_source_set_actions(m_source, m_drag.actions);
  }
  wl_data_device_start_drag(m_device, m_source, origin, m_drag.icon, serial);
  kLog.debug("drag started with {} types", m_drag.mimeTypes.size());
  return true;
}

namespace {
  using Later = std::function<void(const std::string& mime, std::function<void(const std::string&)> reply)>;

  // Answers a source's send through `later`; the pipe closes empty if the reply never comes.
  void sendLater(const Later& later, const std::string& mime, int fd) {
    struct Pipe {
      int fd;
      ~Pipe() {
        if (fd >= 0) ::close(fd);
      }
    };
    auto pipe = std::make_shared<Pipe>(fd);
    later(mime, [pipe](const std::string& bytes) {
      if (pipe->fd < 0) return;
      pipe_io::sendBytes(std::exchange(pipe->fd, -1), bytes);
    });
  }

  // `source` is a Drag or a Selection.
  void send(const auto& source, const std::string& mime, int fd) {
    if (mime == file_transfer::kMime) {
      return sendLater(
          [&source](const std::string&, std::function<void(const std::string&)> reply) {
            if (!source.dataLater) return file_transfer::key(source.data ? source.data(uri::kUriListMime) : std::string(), std::move(reply));
            source.dataLater(uri::kUriListMime, [reply = std::move(reply)](const std::string& uris) { file_transfer::key(uris, reply); });
          },
          mime, fd);
    }
    if (source.dataLater) return sendLater(source.dataLater, mime, fd);
    pipe_io::sendBytes(fd, source.data ? source.data(mime) : std::string());
  }
}

void DragAndDrop::onSourceSend(const char* mime, int fd) { send(m_drag, mime, fd); }

void DragAndDrop::onSourceDone(bool dropped) {
  if (m_source == nullptr) {
    return;
  }
  wl_data_source_destroy(m_source);
  m_source = nullptr;
  auto finished = std::exchange(m_drag.finished, {});
  auto receipt = std::exchange(m_drag.receipt, {});
  const auto action = m_sourceAction;
  const bool performed = std::exchange(m_performed, false);
  m_drag = {};
  kLog.debug("drag {} action {}", dropped ? "dropped" : "cancelled", m_sourceAction);
  if (finished) {
    finished(dropped ? action : None, dropped);
  }
  if (receipt) receipt(performed, dropped, action);
}

void DragAndDrop::setTarget(wl_surface* surface, Target target) {
  m_targets[surface] = std::make_shared<Target>(std::move(target));
}

void DragAndDrop::clearTarget(wl_surface* surface) {
  m_targets.erase(surface);
  m_receivers.erase(surface);
  if (m_over == surface) {
    m_over = nullptr;
  }
}

void DragAndDrop::onDataOffer(wl_data_offer* offer) {
  m_offers[offer] = {};
  wl_data_offer_add_listener(offer, &kOfferListener, this);
}

void DragAndDrop::onOfferMime(wl_data_offer* offer, const char* mime) { m_offers[offer].emplace_back(mime); }

void DragAndDrop::releaseOffer(wl_data_offer* offer) {
  if (offer == nullptr) {
    return;
  }
  m_offers.erase(offer);
  wl_data_offer_destroy(offer);
}

void DragAndDrop::onSelection(wl_data_offer* offer) {
  // The new clipboard replaces the old one; null = empty. Our own source comes back as an offer too.
  if (m_selectionOffer != nullptr && m_selectionOffer != offer) {
    releaseOffer(m_selectionOffer);
  }
  m_selectionOffer = offer != m_offer ? offer : nullptr;
  if (m_selectionChanged) {
    m_selectionChanged();
  }
}

bool DragAndDrop::setSelection(std::uint32_t serial, Selection selection) {
  // The new source replaces the old one before the old is destroyed: destroying the live selection source first
  // empties the clipboard for a moment, and a clipboard manager then restores the old content over the new.
  wl_data_source* previous = m_selectionSource;
  m_selection = std::move(selection);
  offerFiles(m_selection.mimeTypes);
  m_selectionSource = wl_data_device_manager_create_data_source(m_manager);
  wl_data_source_add_listener(m_selectionSource, &kSelectionListener, this);
  for (const std::string& mime : m_selection.mimeTypes) {
    wl_data_source_offer(m_selectionSource, mime.c_str());
  }
  wl_data_device_set_selection(m_device, m_selectionSource, serial);
  if (previous != nullptr) {
    wl_data_source_destroy(previous);
  }
  wl_display_flush(m_connection.display());
  kLog.debug("selection set with {} types", m_selection.mimeTypes.size());
  return true;
}

void DragAndDrop::onSelectionSend(const char* mime, int fd) {
  if (!std::ranges::contains(m_selection.mimeTypes, std::string_view(mime))) return pipe_io::sendBytes(fd, {});
  send(m_selection, mime, fd);
}

void DragAndDrop::readOwnedSelection(const std::vector<std::string>& accepted,
                                     std::function<void(const std::string& mime, std::string bytes)> done) const {
  const auto mime = std::ranges::find_if(accepted, [&](const std::string& m) {
    return ownsSelection() && std::ranges::contains(m_selection.mimeTypes, m);
  });
  if (mime == accepted.end()) return done({}, {});
  if (m_selection.dataLater) {
    return m_selection.dataLater(*mime, [type = *mime, done = std::move(done)](const std::string& bytes) { done(type, bytes); });
  }
  done(*mime, m_selection.data ? m_selection.data(*mime) : std::string());
}

void DragAndDrop::onSelectionCancelled() {
  // Another client took the clipboard.
  if (m_selectionSource != nullptr) {
    wl_data_source_destroy(m_selectionSource);
    m_selectionSource = nullptr;
  }
  m_selection = {};
}

std::vector<std::string> DragAndDrop::selectionTypes() const {
  if (m_selectionOffer == nullptr) {
    return {};
  }
  const auto it = m_offers.find(m_selectionOffer);
  return it != m_offers.end() ? it->second : std::vector<std::string>{};
}

void DragAndDrop::readSelection(const std::vector<std::string>& accepted,
                                std::function<void(const std::string& mime, std::string bytes)> done,
                                std::size_t maxBytes) {
  const std::vector<std::string> offered = selectionTypes();
  const auto mime = std::ranges::find_if(accepted, [&](const std::string& m) { return std::ranges::contains(offered, m); });
  int fds[2];
  if (mime == accepted.end() || ::pipe2(fds, O_CLOEXEC) != 0) {
    DeferredCall::callLater([done = std::move(done)] { done({}, {}); });
    return;
  }
  wl_data_offer_receive(m_selectionOffer, mime->c_str(), fds[1]);
  ::close(fds[1]);
  wl_display_flush(m_connection.display());
  pipe_io::readPipeAsync(
      fds[0], maxBytes, std::weak_ptr<bool>(m_alive),
      [mime = *mime, done = std::move(done)](pipe_io::ReadResult read) {
        if (read.ok()) {
          done(mime, std::move(read.bytes));
        } else {
          done({}, {});
        }
      }
  );
}

void DragAndDrop::onEnter(std::uint32_t serial, wl_surface* surface, float x, float y, wl_data_offer* offer) {
  if (m_offer != nullptr && m_offer != offer) {
    releaseOffer(m_offer);
  }
  m_offer = offer;
  m_over = surface;
  m_enterSerial = serial;
  m_mime.clear();
  m_action = kUnset; // a new offer: the first motion always answers
  m_offerAction = None;
  if (offer == nullptr) {
    return;
  }
  const auto& mimes = m_offers[offer];
  const auto receiver = m_receivers.find(surface);
  const auto& accepted = receiver != m_receivers.end() ? receiver->second.accepted : m_accepted;
  m_receiving = false;
  m_defaultType = false;
  for (const std::string& want : accepted) {
    if (std::ranges::contains(mimes, want)) {
      m_mime = want;
      m_defaultType = std::ranges::contains(m_accepted, want);
      break;
    }
  }
  tellOver(x, y);
  auto it = m_targets.find(surface);
  if (it == m_targets.end() || m_mime.empty() || (it->second->enter && !it->second->enter(mimes))) {
    wl_data_offer_accept(offer, serial, nullptr);
    if (v3(offer)) {
      wl_data_offer_set_actions(offer, None, None);
    }
    m_mime.clear();
    return;
  }
  updateAction(x, y);
}

void DragAndDrop::updateAction(float x, float y) {
  m_x = x;
  m_y = y;
  auto it = m_targets.find(m_over);
  if (m_offer == nullptr || m_mime.empty() || it == m_targets.end()) {
    return;
  }
  std::uint32_t action = it->second->motion ? it->second->motion(x, y) : static_cast<std::uint32_t>(Copy);
  const auto receiver = m_receivers.find(m_over);
  const bool receiving = receiver != m_receivers.end() && receiver->second.contains(x, y);
  if (receiving && action != None) action = Copy;
  if (!receiving && !m_defaultType) action = None;
  if (action == m_action && receiving == m_receiving) {
    return;
  }
  m_action = action;
  m_receiving = receiving;
  wl_data_offer_accept(m_offer, m_enterSerial, action == None ? nullptr : m_mime.c_str());
  if (v3(m_offer)) {
    wl_data_offer_set_actions(m_offer, action == None ? None : receiving ? Copy : (Copy | Move | Ask), action);
  }
}

void DragAndDrop::tellOver(float x, float y) {
  const auto it = m_targets.find(m_over);
  const auto offer = m_offers.find(m_offer);
  if (it == m_targets.end() || !it->second->over || offer == m_offers.end()) {
    return;
  }
  const auto target = it->second; // it may let go of its surface
  const std::vector<std::string> mimes = offer->second;
  const DragPoint at{.x = x, .y = y, .mimes = mimes};
  target->over(&at);
}

void DragAndDrop::tellGone() {
  if (const auto it = m_targets.find(m_over); it != m_targets.end() && it->second->over) {
    const auto target = it->second;
    target->over(nullptr);
  }
}

void DragAndDrop::onMotion(float x, float y) {
  tellOver(x, y);
  updateAction(x, y);
}

void DragAndDrop::onLeave() {
  tellGone();
  if (auto it = m_targets.find(m_over); it != m_targets.end() && it->second->leave) {
    it->second->leave();
  }
  releaseOffer(m_offer);
  m_offer = nullptr;
  m_over = nullptr;
  m_action = kUnset;
}

void DragAndDrop::onDrop() {
  tellGone(); // before the bytes are read, which takes a moment
  auto it = m_targets.find(m_over);
  if (m_offer == nullptr || m_mime.empty() || m_action == None || m_action == kUnset || it == m_targets.end()) {
    onLeave();
    return;
  }
  int fds[2];
  if (::pipe2(fds, O_CLOEXEC) != 0) {
    std::function<void(bool)> settled;
    if (auto r = m_receivers.find(m_over); m_receiving && r != m_receivers.end()) settled = r->second.settled;
    onLeave();
    if (settled) settled(false);
    return;
  }
  wl_data_offer_receive(m_offer, m_mime.c_str(), fds[1]);
  ::close(fds[1]);
  wl_display_flush(m_connection.display());
  wl_data_offer* offer = std::exchange(m_offer, nullptr);
  const float x = m_x;
  const float y = m_y;
  // The compositor's negotiated action (v3) wins over our preference: a source that only copies turns Move into Copy.
  const std::uint32_t preferred = std::exchange(m_action, None);
  const std::uint32_t negotiated = std::exchange(m_offerAction, None);
  const std::uint32_t action = negotiated != None ? negotiated : preferred;
  wl_surface* surface = std::exchange(m_over, nullptr);
  const std::string mime = m_mime;
  const auto alive = std::weak_ptr(m_alive);
  const auto id = m_nextDrop++;
  auto& pendingDrop = m_pendingDrops.try_emplace(offer, PendingDrop{.id = id, .deadline = {}, .receipt = {}}).first->second;
  const auto active = [this, alive, offer, id] {
    if (alive.expired()) return false;
    const auto pending = m_pendingDrops.find(offer);
    return pending != m_pendingDrops.end() && pending->second.id == id;
  };
  const auto custom = m_receiving ? m_receivers.find(surface) : m_receivers.end();
  const auto commit = [this, offer, action, active,
                       settled = custom == m_receivers.end() ? std::function<void(bool)>{} : custom->second.settled](
                          bool accepted) {
    if (!active() || !m_pendingDrops.at(offer).receipt.finish(accepted)) return;
    m_pendingDrops.erase(offer);
    if (accepted && v3(offer)) {
      // Finish under Ask is a protocol error. Copy leaves the source's files alone.
      if (action == Ask) wl_data_offer_set_actions(offer, Copy, Copy);
      wl_data_offer_finish(offer);
    }
    releaseOffer(offer);
    if (settled) settled(accepted);
  };
  const auto adopt = [this, offer, active] {
    if (!active()) return false;
    auto& pending = m_pendingDrops.at(offer);
    if (!pending.receipt.take()) return false;
    pending.deadline.stop();
    return true;
  };
  pendingDrop.deadline.start(kDropDeadline, [this, offer, active, commit] {
    if (active() && m_pendingDrops.at(offer).receipt.canExpire()) commit(false);
  });
  if (m_receiving) {
    const auto receiver = m_receivers.find(surface);
    if (receiver == m_receivers.end()) {
      ::close(fds[0]);
      commit(false);
      return;
    }
    const auto& target = receiver->second;
    const auto released = target.released;
    if (v3(offer) && negotiated != Copy) {
      ::close(fds[0]);
      if (released) released();
      return commit(false);
    }
    // A receiver may disappear while its source writes the pipe.
    const auto limit = target.limit(mime);
    auto receive = target.begin();
    const auto failed = [tooLarge = target.tooLarge, commit](const std::string& type, const pipe_io::ReadResult& read) {
      if (read.error == pipe_io::ReadError::TooLarge && tooLarge) tooLarge(type);
      commit(false);
    };
    std::function<void()> fallback;
    if (mime == uri::kUriListMime) {
      const auto& types = m_offers[offer];
      for (const auto& candidate : target.accepted) {
        if (candidate == mime || !std::ranges::contains(types, candidate)) continue;
        fallback = [this, alive, offer, candidate, cap = target.limit(candidate), receive, active, commit, failed] {
          if (!active()) return;
          int other[2];
          if (::pipe2(other, O_CLOEXEC) != 0) return commit(false);
          wl_data_offer_receive(offer, candidate.c_str(), other[1]);
          ::close(other[1]);
          wl_display_flush(m_connection.display());
          pipe_io::readPipeAsync(other[0], cap, alive, [candidate, receive, active, commit, failed](pipe_io::ReadResult read) {
            if (!active()) return;
            if (!read.ok()) return failed(candidate, read);
            receive(candidate, std::move(read.bytes), commit, {});
          });
        };
        break;
      }
    }
    if (released) released();
    pipe_io::readPipeAsync(fds[0], limit, alive,
      [receive = std::move(receive), mime, active, adopt, commit, failed, fallback = std::move(fallback)](pipe_io::ReadResult read) {
        if (!active()) return;
        if (!read.ok()) return failed(mime, read);
        if (!adopt()) return;
        receive(mime, std::move(read.bytes), commit, fallback);
      });
    return;
  }
  const auto target = std::weak_ptr(it->second);
  // A drop belongs to a particular registration, not to a recycled wl_surface address.
  const auto registered = [this, active, surface, target] {
    if (!active()) return false;
    const auto it = m_targets.find(surface);
    const auto receiver = target.lock();
    return receiver && it != m_targets.end() && it->second == receiver;
  };
  pipe_io::readPipeAsync(fds[0], static_cast<std::size_t>(-1), alive,
      [active, registered, adopt, x, y, action, mime, target, commit](pipe_io::ReadResult read) {
        if (!active()) return;
        const auto receiver = target.lock();
        if (!read.ok() || !registered() || !receiver->drop) return commit(false);
        receiver->drop(x, y, action, mime, std::move(read.bytes),
                       DropReceipt{.acquire = [registered, adopt] { return registered() && adopt(); }, .finish = commit});
      });
}
