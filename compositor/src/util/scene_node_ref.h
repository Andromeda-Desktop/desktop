#pragma once

#include <wayland-server-core.h>

namespace andromeda {

  // A pointer to a wlroots scene node T (wlr_scene_blur, wlr_scene_shadow, anything with a `node` member) that turns
  // null when the node is destroyed, also by its parent tree's recursive destroy. Movable: the listener follows it.
  template <class T> class SceneNodeRef {
  public:
    SceneNodeRef() noexcept { m_destroy.link.next = nullptr; }
    explicit SceneNodeRef(T* target) noexcept : SceneNodeRef() { reset(target); }
    SceneNodeRef(SceneNodeRef&& other) noexcept : SceneNodeRef() { takeFrom(other); }
    SceneNodeRef& operator=(SceneNodeRef&& other) noexcept {
      if (this != &other) {
        takeFrom(other);
      }
      return *this;
    }
    SceneNodeRef& operator=(T* target) noexcept {
      reset(target);
      return *this;
    }
    SceneNodeRef(const SceneNodeRef&) = delete;
    SceneNodeRef& operator=(const SceneNodeRef&) = delete;
    ~SceneNodeRef() { unlink(); }

    [[nodiscard]] T* get() const noexcept { return m_target; }
    operator T*() const noexcept { return m_target; } // NOLINT(google-explicit-constructor)
    T* operator->() const noexcept { return m_target; }

    void reset(T* target = nullptr) noexcept {
      unlink();
      m_target = target;
      if (target != nullptr) {
        m_destroy.notify = &SceneNodeRef::onDestroy;
        wl_signal_add(&target->node.events.destroy, &m_destroy);
      }
    }

    T* release() noexcept {
      T* target = m_target;
      unlink();
      m_target = nullptr;
      return target;
    }

  private:
    // Takes the listener's place in the signal list, so a move needs no complete T.
    void takeFrom(SceneNodeRef& other) noexcept {
      unlink();
      m_target = other.m_target;
      other.m_target = nullptr;
      if (other.m_destroy.link.next != nullptr) {
        m_destroy.notify = &SceneNodeRef::onDestroy;
        wl_list_insert(&other.m_destroy.link, &m_destroy.link);
        other.unlink();
      }
    }

    void unlink() noexcept {
      if (m_destroy.link.next != nullptr) {
        wl_list_remove(&m_destroy.link);
        m_destroy.link.next = nullptr;
        m_destroy.link.prev = nullptr;
      }
    }

    static void onDestroy(wl_listener* listener, void* /*data*/) {
      SceneNodeRef* self = wl_container_of(listener, self, m_destroy); // NOLINT(modernize-use-auto)
      self->unlink();
      self->m_target = nullptr;
    }

    T* m_target = nullptr;
    wl_listener m_destroy{};
  };

} // namespace andromeda
