#include "shell/shelf/shelf.h"

#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "shell/osd/toast_overlay.h"

#include <string>

namespace shelf {
  namespace {
    std::string noticeText(Reason reason, const std::string& name) {
      switch (reason) {
        case Reason::None: break;
        case Reason::Refused: return i18n::tr("shelf.notice.refused");
        case Reason::OnlyWeb: return i18n::tr("shelf.notice.only-web");
        case Reason::Full: return i18n::tr("shelf.notice.full");
        case Reason::ImageTooLarge: return i18n::tr("shelf.notice.image-too-large");
        case Reason::TextTooLarge: return i18n::tr("shelf.notice.text-too-large");
        case Reason::SomeRefused: return i18n::tr("shelf.notice.some-refused");
        case Reason::Unpinned: return i18n::tr("shelf.notice.unpinned", "name", name);
        case Reason::Removed: return i18n::tr("shelf.notice.removed");
        case Reason::NotRestored: return i18n::tr("shelf.notice.not-restored");
        case Reason::NotSaved: return i18n::tr("shelf.notice.not-saved");
      }
      return {};
    }
  }

  Shelf::Shelf(ShellWaylandConnection& connection, ConfigService& config, RenderContext& context, DockHooks dock,
               ToastOverlay& toast)
      : m_wayland(connection), m_dock(std::move(dock)), m_toast(toast),
        m_store([this](Reason reason, const std::string& name, auto undo) {
                  const bool done = reason == Reason::Removed || reason == Reason::Unpinned;
                  m_undoReceipt = done ? m_toast.show(noticeText(reason, name), std::move(undo))
                                       : m_toast.showProblem(noticeText(reason, name));
                },
                [this] { changed(); }),
        m_edge(m_store, connection, config, context, m_dock.visibleOn) {}

  void Shelf::stop() {
    m_alive.reset();
    m_wayland.setShelfDragCallback({});
    m_dock.setShelf(nullptr, {});
  }

  void Shelf::start(DirectoryWatcher& dirs) {
    m_wayland.setShelfDragCallback([this](const auto& event) { onDrag(event); });
    m_dock.setShelf(&m_store, [this, alive = std::weak_ptr(m_alive)] {
      if (!alive.expired()) DeferredCall::callLaterIfAlive(m_alive, [this] { m_edge.sync(); });
    });
    m_store.start(dirs);
  }

  void Shelf::lock(bool locked) {
    m_store.setLocked(locked);
    if (locked) {
      m_undoReceipt = 0;
      if (m_listener.locked) m_listener.locked();
    } else {
      m_store.validate();
    }
    changed();
  }

  void Shelf::say(std::string text) { m_toast.show(std::move(text)); }

  void Shelf::warn(std::string text) { m_toast.showProblem(std::move(text)); }

  bool Shelf::undo() { return m_toast.undo(m_undoReceipt); }

  void Shelf::changed() {
    m_dock.shelfChanged();
    m_edge.sync();
    if (m_onChanged) {
      m_onChanged();
    }
    if (m_listener.changed) {
      m_listener.changed();
    }
  }

  void Shelf::onDrag(const ShellWaylandConnection::ShelfDrag& event) {
    if (m_store.outgoing(event.id, event.own, event.ended, event.dropped, event.alt)) return;
    m_edge.drag(event);
  }
}
