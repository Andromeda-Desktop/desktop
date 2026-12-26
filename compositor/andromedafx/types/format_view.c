#include "types/format_view.h"

#include <drm_fourcc.h>
#include <stdlib.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/dmabuf.h>
#include <wlr/util/addon.h>
#include <wlr/util/log.h>

struct format_view {
  struct wlr_buffer base;
  struct wlr_buffer* source;
  struct wlr_dmabuf_attributes dmabuf; // the fds belong to source
  struct wlr_addon addon;              // on source
  struct wl_listener release;
  bool source_locked;
  bool drawn; // every pixel of the memory was last drawn through this view
};

static const struct wlr_buffer_impl format_view_impl;

static struct format_view* format_view_from_buffer(struct wlr_buffer* buffer) {
  struct format_view* view = wl_container_of(buffer, view, base);
  return view;
}

static void format_view_destroy(struct wlr_buffer* buffer) {
  struct format_view* view = format_view_from_buffer(buffer);
  struct wlr_buffer* source = view->source_locked ? view->source : NULL;
  wl_list_remove(&view->release.link);
  wlr_addon_finish(&view->addon);
  wlr_buffer_finish(buffer);
  free(view);
  wlr_buffer_unlock(source);
}

static bool format_view_get_dmabuf(struct wlr_buffer* buffer, struct wlr_dmabuf_attributes* attribs) {
  *attribs = format_view_from_buffer(buffer)->dmabuf;
  return true;
}

static const struct wlr_buffer_impl format_view_impl = {
    .destroy = format_view_destroy,
    .get_dmabuf = format_view_get_dmabuf,
};

static void format_view_source_destroyed(struct wlr_addon* addon) {
  struct format_view* view = wl_container_of(addon, view, addon);
  wlr_buffer_drop(&view->base);
}

static const struct wlr_addon_interface format_view_addon_impl = {
    .name = "andromedafx_format_view",
    .destroy = format_view_source_destroyed,
};

static void format_view_handle_release(struct wl_listener* listener, void* data) {
  struct format_view* view = wl_container_of(listener, view, release);
  // A plain lock taken after the last holder left, as a look at the frame on screen takes, never locked the source.
  if (!view->source_locked) {
    return;
  }
  if (view->source->dropped && view->source->n_locks == 1) {
    // This unlock would destroy the source, and with it this view under wlr_buffer_unlock. Dropped, the view goes when
    // that call returns to wlroots, and unlocks the source last.
    view->base.dropped = true;
    return;
  }
  view->source_locked = false;
  wlr_buffer_unlock(view->source);
}

struct wlr_buffer* format_view_find(struct wlr_buffer* source) {
  struct wlr_addon* addon = wlr_addon_find(&source->addons, NULL, &format_view_addon_impl);
  struct format_view* view = addon != NULL ? wl_container_of(addon, view, addon) : NULL;
  return view != NULL ? &view->base : NULL;
}

struct wlr_buffer* format_view_source(struct wlr_buffer* buffer) {
  return buffer->impl == &format_view_impl ? format_view_from_buffer(buffer)->source : buffer;
}

bool format_view_begin_draw(struct wlr_buffer* target) {
  const bool is_view = target->impl == &format_view_impl;
  struct wlr_buffer* found = is_view ? target : format_view_find(target);
  if (found == NULL) {
    return false;
  }
  struct format_view* view = format_view_from_buffer(found);
  const bool stale = is_view && !view->drawn;
  view->drawn = is_view;
  return stale;
}

struct wlr_buffer* format_view_lock(struct wlr_buffer* source, bool alpha) {
  static const uint32_t formats[][2] = {
      {DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888},
      {DRM_FORMAT_XBGR8888, DRM_FORMAT_ABGR8888},
      {DRM_FORMAT_XRGB2101010, DRM_FORMAT_ARGB2101010},
      {DRM_FORMAT_XBGR2101010, DRM_FORMAT_ABGR2101010},
  };
  struct wlr_dmabuf_attributes dmabuf;
  if (!wlr_buffer_get_dmabuf(source, &dmabuf)) {
    return NULL;
  }
  uint32_t format = DRM_FORMAT_INVALID;
  for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
    if (dmabuf.format == formats[i][alpha]) {
      return wlr_buffer_lock(source);
    }
    if (dmabuf.format == formats[i][!alpha]) {
      format = formats[i][alpha];
    }
  }
  if (format == DRM_FORMAT_INVALID) {
    return NULL;
  }
  struct wlr_buffer* found = format_view_find(source);
  struct format_view* view = found != NULL ? format_view_from_buffer(found) : NULL;
  if (view == NULL) {
    view = calloc(1, sizeof(*view));
    if (view == NULL) {
      wlr_log(WLR_ERROR, "failed to allocate a format view");
      return NULL;
    }
    wlr_buffer_init(&view->base, &format_view_impl, source->width, source->height);
    view->source = source;
    view->dmabuf = dmabuf;
    view->dmabuf.format = format;
    wlr_addon_init(&view->addon, &source->addons, NULL, &format_view_addon_impl);
    view->release.notify = format_view_handle_release;
    wl_signal_add(&view->base.events.release, &view->release);
  }
  if (!view->source_locked) {
    view->source_locked = true;
    wlr_buffer_lock(source);
  }
  return wlr_buffer_lock(&view->base);
}
