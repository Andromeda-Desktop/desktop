#include "server/toplevel_thumbnail.h"

#include "andromeda-toplevel-thumbnail-v1-server-protocol.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "output/output.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "view/view.h"

#include <algorithm>
#include <vector>

namespace andromeda {

  namespace {
    constexpr uint32_t kVersion = 1;
  } // namespace

  struct ToplevelThumbnailCallbacks {
    static const struct andromeda_toplevel_thumbnail_manager_v1_interface kManager;

    static void sourceDestroyed(wl_listener* listener, void* /*data*/) {
      ToplevelThumbnailSource* entry = wl_container_of(listener, entry, sourceDestroy);
      wl_list_remove(&entry->sourceDestroy.link);
      wl_list_remove(&entry->resourceDestroy.link);
      if (entry->view != nullptr) {
        entry->view->removeThumbnailSource(entry);
      }
      if (entry->manager != nullptr) {
        std::erase(entry->manager->m_sources, entry);
      }
      delete entry;
    }

    // A session may outlive the source object (a client disconnect destroys the source first); the source then stays
    // until the session ends, so the session's end still finds its window.
    static void resourceDestroyed(wl_listener* listener, void* /*data*/) {
      ToplevelThumbnailSource* entry = wl_container_of(listener, entry, resourceDestroy);
      wl_list_remove(&entry->resourceDestroy.link);
      wl_list_init(&entry->resourceDestroy.link);
      entry->resource = nullptr;
      if (entry->manager != nullptr) {
        entry->manager->scheduleRelease();
      }
    }

    static void createSource(
        wl_client* client, wl_resource* managerResource, uint32_t id, wl_resource* handleResource, uint32_t maxWidth,
        uint32_t maxHeight
    ) {
      if (maxWidth == 0 || maxHeight == 0) {
        wl_resource_post_error(
            managerResource, ANDROMEDA_TOPLEVEL_THUMBNAIL_MANAGER_V1_ERROR_INVALID_SIZE,
            "max_width and max_height must be positive"
        );
        return;
      }
      auto* manager = static_cast<ToplevelThumbnailManager*>(wl_resource_get_user_data(managerResource));
      const PolicyContext& context = manager->m_context;
      wlr_ext_foreign_toplevel_handle_v1* handle = wlr_ext_foreign_toplevel_handle_v1_from_resource(handleResource);
      auto* view = handle != nullptr ? static_cast<View*>(handle->data) : nullptr;
      wlr_scene_tree* captureTree = view != nullptr ? view->captureTree() : nullptr;
      wlr_ext_image_capture_source_v1* source = nullptr;
      if (captureTree != nullptr && !context.model.session.locked()) {
        source = wlr_ext_image_capture_source_v1_create_with_scene_node(
            &captureTree->node, wl_display_get_event_loop(context.model.device.display()),
            context.model.device.allocator(), context.model.device.renderer()
        );
      }
      // An inert source: the client's capture session gets `stopped` at once.
      if (source == nullptr) {
        wlr_ext_image_capture_source_v1_create_resource(nullptr, client, id);
        return;
      }

      if (Output* output = view->currentOutput()) {
        andromedafx_scene_capture_source_set_scale(source, output->wlr()->scale);
      }
      andromedafx_scene_capture_source_set_bounds(source, maxWidth, maxHeight);
      if (!wlr_ext_image_capture_source_v1_create_resource(source, client, id)) {
        andromedafx_scene_capture_source_destroy(source);
        return;
      }

      auto* entry = new ToplevelThumbnailSource{
          .manager = manager, .view = view, .source = source, .resource = wl_client_get_object(client, id),
      };
      manager->m_sources.push_back(entry);
      entry->sourceDestroy.notify = sourceDestroyed;
      wl_signal_add(&source->events.destroy, &entry->sourceDestroy);
      entry->resourceDestroy.notify = resourceDestroyed;
      wl_resource_add_destroy_listener(entry->resource, &entry->resourceDestroy);
      view->addThumbnailSource(entry);
      view->refreshCaptureHidden();
    }

    static void bind(wl_client* client, void* data, uint32_t version, uint32_t id) {
      wl_resource* resource = wl_resource_create(
          client, &andromeda_toplevel_thumbnail_manager_v1_interface, static_cast<int>(version), id
      );
      if (resource == nullptr) {
        wl_client_post_no_memory(client);
        return;
      }
      wl_resource_set_implementation(resource, &kManager, data, nullptr);
    }
  };

  const struct andromeda_toplevel_thumbnail_manager_v1_interface ToplevelThumbnailCallbacks::kManager = {
      .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
      .create_source = ToplevelThumbnailCallbacks::createSource,
  };

  ToplevelThumbnailManager::ToplevelThumbnailManager(const PolicyContext& context) : m_context(context) {
    m_global = wl_global_create(
        context.model.device.display(), &andromeda_toplevel_thumbnail_manager_v1_interface, static_cast<int>(kVersion),
        this, ToplevelThumbnailCallbacks::bind
    );
  }

  ToplevelThumbnailManager::~ToplevelThumbnailManager() {
    for (ToplevelThumbnailSource* entry : m_sources) {
      entry->manager = nullptr;
    }
    if (m_releaseIdle != nullptr) {
      wl_event_source_remove(m_releaseIdle);
    }
    if (m_global != nullptr) {
      wl_global_destroy(m_global);
    }
  }

  void ToplevelThumbnailManager::scheduleRelease() {
    if (m_releaseIdle == nullptr) {
      m_releaseIdle =
          wl_event_loop_add_idle(wl_display_get_event_loop(m_context.model.device.display()), releaseUnused, this);
    }
  }

  void ToplevelThumbnailManager::releaseUnused(void* data) {
    auto* self = static_cast<ToplevelThumbnailManager*>(data);
    self->m_releaseIdle = nullptr;
    std::vector<wlr_ext_image_capture_source_v1*> unused;
    for (const ToplevelThumbnailSource* entry : self->m_sources) {
      if (entry->resource == nullptr && !self->m_context.requests.sourceCaptured(entry->source)) {
        unused.push_back(entry->source);
      }
    }
    // Each destroy frees its entry through sourceDestroyed, which edits m_sources.
    for (wlr_ext_image_capture_source_v1* source : unused) {
      andromedafx_scene_capture_source_destroy(source);
    }
  }

  void ToplevelThumbnailManager::sessionEnded(const wlr_ext_image_capture_source_v1* source) {
    if (std::ranges::contains(m_sources, source, &ToplevelThumbnailSource::source)) {
      scheduleRelease();
    }
  }

  void ToplevelThumbnailManager::rendererChanged(wlr_allocator* allocator, wlr_renderer* renderer) {
    const std::vector<ToplevelThumbnailSource*> sources = m_sources;
    for (const ToplevelThumbnailSource* entry : sources) {
      if (!andromedafx_scene_capture_source_init_render(entry->source, allocator, renderer)) {
        andromedafx_scene_capture_source_destroy(entry->source);
      }
    }
  }

} // namespace andromeda
