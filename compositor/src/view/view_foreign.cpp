#include "config/config.h"
#include "config/resolve.h"
#include "core/log.h"
#include "model/focus_port.h"
#include "model/layer_host.h"
#include "model/model_context.h"
#include "model/model_events.h"
#include "model/overview_port.h"
#include "model/pointer_port.h"
#include "output/output.h"
#include "output/screens.h"
#include "view/thumbnail_source.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

namespace andromeda {

  namespace {
    constexpr Logger kLog("view");
  } // namespace

  void View::setForeignActivated(bool activated) {
    if (m_activated == activated) {
      return;
    }
    m_activated = activated;
    if (m_foreign != nullptr) {
      wlr_foreign_toplevel_handle_v1_set_activated(m_foreign, activated);
    }
    m_model.ports.events->windowsChanged();
  }

  void View::updateForeignIdentity(bool titleOnly) {
    if (m_foreign != nullptr) {
      wlr_foreign_toplevel_handle_v1_set_title(m_foreign, title() != nullptr ? title() : "");
      wlr_foreign_toplevel_handle_v1_set_app_id(m_foreign, appId() != nullptr ? appId() : "");
    }
    if (m_extForeign != nullptr) {
      const wlr_ext_foreign_toplevel_handle_v1_state state = {
          .title = title(),
          .app_id = appId(),
      };
      wlr_ext_foreign_toplevel_handle_v1_update_state(m_extForeign, &state);
    }
    m_model.ports.events->windowsChanged(!titleOnly);
  }

  void View::updateForeignParent() {
    if (m_foreign != nullptr) {
      const View* parent = shellParent();
      wlr_foreign_toplevel_handle_v1_set_parent(m_foreign, parent != nullptr ? parent->m_foreign : nullptr);
    }
  }

  void View::updateForeignState() {
    if (m_foreign == nullptr) {
      return;
    }
    wlr_foreign_toplevel_handle_v1_set_maximized(m_foreign, currentMaximized());
    wlr_foreign_toplevel_handle_v1_set_fullscreen(m_foreign, currentFullscreen());
  }

  void View::enterForeignOutput() {
    Output* output = nullptr;
    if (m_workspace != nullptr && m_workspace->group() != nullptr && m_workspace->group()->output() != nullptr) {
      output = m_workspace->group()->output();
    } else {
      output = m_model.screens.fromWlr(m_model.screens.preferred());
    }
    enterForeignOutput(output);
  }

  void View::enterForeignOutput(Output* output) {
    wlr_output* wlrOutput = output != nullptr ? output->wlr() : nullptr;
    if (m_foreign == nullptr || wlrOutput == m_foreignOutput) {
      return;
    }
    leaveForeignOutput();
    if (wlrOutput != nullptr) {
      wlr_foreign_toplevel_handle_v1_output_enter(m_foreign, wlrOutput);
      m_foreignOutput = wlrOutput;
    }
  }

  void View::leaveForeignOutput() {
    if (m_foreign == nullptr || m_foreignOutput == nullptr) {
      return;
    }
    wlr_foreign_toplevel_handle_v1_output_leave(m_foreign, m_foreignOutput);
    m_foreignOutput = nullptr;
  }

  void View::onForeignActivate(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_foreignActivate);
    self->handleForeignActivate();
  }

  void View::onForeignClose(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_foreignClose);
    self->handleForeignClose();
  }

  void View::onForeignMinimize(wl_listener* listener, void* data) {
    View* self = wl_container_of(listener, self, m_foreignMinimize);
    self->handleForeignMinimize(data);
  }

  void View::onForeignRectangle(wl_listener* listener, void* data) {
    View* self = wl_container_of(listener, self, m_foreignRectangle);
    self->handleForeignRectangle(data);
  }

  void View::onForeignDestroy(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_foreignDestroy);
    self->handleForeignDestroy();
  }

  void View::handleSetTitle() {
    syncSsdFrame();
    updateForeignIdentity(true);
    if (m_workspace != nullptr) {
      m_workspace->tabs().memberChanged(this);
    }
    // A title the client set settles the opening rules even when it is empty: an empty title is matchable, an absent
    // one is not. applyWindowRules refreshes dynamic effects itself.
    if (!m_opening.namesSettled() && title() != nullptr) {
      m_opening.settleNames(ruleText(appId()), ruleText(title()));
      applyWindowRules();
    } else {
      applyDynamicRules();
    }
    // A rule may opt this dialog, or the dialogs of this window, out of attaching by title.
    if (mapped()) {
      reconcileAttachment();
      reconcileDialogAttachments();
    }
  }

  void View::handleSetAppId() {
    kLog.debug("app_id='{}'", appId() != nullptr ? appId() : "");
    updateForeignIdentity();
    // A tab without a title is labelled with its app id.
    if (m_workspace != nullptr) {
      m_workspace->tabs().memberChanged(this);
    }
    if (!m_opening.namesSettled()) {
      // Title hasn't arrived yet. If no rule cares about title, we can settle now.
      // Otherwise only update non-disruptive effects; disruptive rules wait for the title.
      if (!anyWindowRuleHasTitlePattern(config())) {
        m_opening.settleNames(ruleText(appId()), ruleText(title()));
        applyWindowRules();
      } else {
        applyDynamicRules();
      }
    } else {
      applyDynamicRules();
    }
    if (mapped()) {
      reconcileAttachment();
      reconcileDialogAttachments();
      if (Output* output = currentOutput()) {
        output->updateHdr();
      }
    }
  }

  void View::handleForeignActivate() {
    if (!mapped()) {
      return;
    }
    Workspace* workspace = m_workspace;
    kLog.debug(
        "foreign-toplevel activate app_id='{}' mapped={} visible={} workspace='{}' other_workspace={}",
        appId() != nullptr ? appId() : "", mapped(), m_onActiveWorkspace, Private{workspace != nullptr ? workspace->name() : ""},
        workspace != nullptr && !workspace->active()
    );
    // A click on the dock, a bar or their popups activated the window: the pointer is already where the user wants it.
    wlr_surface* pointed = m_model.ports.pointer->pointedSurface();
    const bool fromShellClick = pointed != nullptr
        && (wlr_layer_surface_v1_try_from_wlr_surface(wlr_surface_get_root_surface(pointed)) != nullptr
            || wlr_xdg_popup_try_from_wlr_surface(wlr_surface_get_root_surface(pointed)) != nullptr);
    m_model.ports.focus->focusView(this, FocusReason::ForeignActivation);
    const auto& pointer = config().input.cursor;
    const bool follows = workspace != nullptr ? pointer.followsFocusIn(workspace->layoutMode()) : pointer.followsFocus;
    if (follows && !fromShellClick && !m_model.ports.overview->active()) {
      m_model.ports.pointer->warpToView(*this);
    }
  }

  void View::handleForeignClose() { requestClose(); }

  void View::handleForeignMinimize(void* data) {
    if (!mapped()) {
      return;
    }
    // Unminimizing shows the window where it was without focusing it; a taskbar activates separately.
    if (static_cast<wlr_foreign_toplevel_handle_v1_minimized_event*>(data)->minimized) {
      requestMinimize();
    } else {
      setMinimized(false);
    }
  }

  void View::handleForeignRectangle(void* data) {
    const auto* event = static_cast<wlr_foreign_toplevel_handle_v1_set_rectangle_event*>(data);
    m_dockIconBox = LayerHost::boxToLayout(event->surface, {event->x, event->y, event->width, event->height});
  }

  void View::handleForeignDestroy() {
    wl_list_remove(&m_foreignActivate.link);
    wl_list_remove(&m_foreignClose.link);
    wl_list_remove(&m_foreignMinimize.link);
    wl_list_remove(&m_foreignRectangle.link);
    wl_list_remove(&m_foreignDestroy.link);
    m_foreignActivate.link.next = nullptr;
    m_foreignClose.link.next = nullptr;
    m_foreignMinimize.link.next = nullptr;
    m_foreignRectangle.link.next = nullptr;
    m_foreignDestroy.link.next = nullptr;
    m_foreign = nullptr;
    m_foreignOutput = nullptr;
  }

  void View::onExtForeignDestroy(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_extForeignDestroy);
    self->handleExtForeignDestroy();
  }

  void View::handleExtForeignDestroy() {
    wl_list_remove(&m_extForeignDestroy.link);
    m_extForeignDestroy.link.next = nullptr;
    m_extForeign = nullptr;
  }

  void View::onCaptureSourceDestroy(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_captureSourceDestroy);
    self->handleCaptureSourceDestroy();
  }

  void View::handleCaptureSourceDestroy() {
    wl_list_remove(&m_captureSourceDestroy.link);
    m_captureSourceDestroy.link.next = nullptr;
    m_captureSource = nullptr;
  }

  void View::dropThumbnailSources() {
    for (ToplevelThumbnailSource* thumbnail : m_thumbnailSources) {
      thumbnail->view = nullptr;
    }
    m_thumbnailSources.clear();
  }

  bool View::capturesFrom(const wlr_ext_image_capture_source_v1* source) const {
    return source != nullptr
        && (source == m_captureSource
            || std::ranges::any_of(m_thumbnailSources, [source](const ToplevelThumbnailSource* thumbnail) {
                 return thumbnail->source == source;
               }));
  }
} // namespace andromeda
