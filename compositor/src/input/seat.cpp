#include "input/seat.h"

#include "core/render_device.h"
#include "core/session_state.h"
#include "input/cursor.h"
#include "input/input_capture.h"
#include "input/toplevel_drag.h"
#include "model/model_ports.h"
#include "output/output.h"
#include "output/screens.h"
#include "policy/agent_part.h"
#include "policy/policy_context.h"
#include "protocols/uri.h"
#include "scene/scene_layers.h"
#include "seat/focus.h"
#include "seat/keyboard_layout.h"
#include "seat/keyboards.h"
#include "settings/input_settings.h"
#include "shell_link/desktop_shell.h"
#include "wlr.h"

namespace {
  constexpr wlr_keyboard_impl kStandInKeyboardImpl{.name = "andromeda-no-keyboard", .led_update = nullptr};

  wlr_drag* pointerDrag(wlr_seat* seat) {
    wlr_drag* drag = seat->drag;
    return drag != nullptr
            && drag->started
            && !drag->dropped
            && !drag->cancelling
            && drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_POINTER
        ? drag
        : nullptr;
  }
} // namespace

namespace andromeda {

  Seat::Seat(const PolicyContext& context) : m_context(context) {
    m_seat = wlr_seat_create(m_context.model.device.display(), "seat0");
    m_primarySelectionEnabled = inputSettings().middleClickPaste;

    m_cursorShapeManager = wlr_cursor_shape_manager_v1_create(m_context.model.device.display(), 2);
    m_requestSetShape.notify = onRequestSetShape;
    wl_signal_add(&m_cursorShapeManager->events.request_set_shape, &m_requestSetShape);

    m_requestCursor.notify = onRequestCursor;
    wl_signal_add(&m_seat->events.request_set_cursor, &m_requestCursor);

    m_pointerFocusChange.notify = onPointerFocusChange;
    wl_signal_add(&m_seat->pointer_state.events.focus_change, &m_pointerFocusChange);

    m_requestSetSelection.notify = onRequestSetSelection;
    wl_signal_add(&m_seat->events.request_set_selection, &m_requestSetSelection);

    m_requestSetPrimarySelection.notify = onRequestSetPrimarySelection;
    wl_signal_add(&m_seat->events.request_set_primary_selection, &m_requestSetPrimarySelection);

    m_requestStartDrag.notify = onRequestStartDrag;
    wl_signal_add(&m_seat->events.request_start_drag, &m_requestStartDrag);

    m_startDrag.notify = onStartDrag;
    wl_signal_add(&m_seat->events.start_drag, &m_startDrag);
    m_toplevelDrags = std::make_unique<ToplevelDragManager>(context);

    m_standIn.reset(new wlr_keyboard{});
    wlr_keyboard_init(m_standIn.get(), &kStandInKeyboardImpl, "Andromeda without a keyboard");
    applyKeymap();
    setKeyboard(nullptr);
  }

  void Seat::KeyboardDeleter::operator()(wlr_keyboard* keyboard) const {
    wlr_keyboard_finish(keyboard);
    delete keyboard;
  }

  Seat::~Seat() {
    m_toplevelDrags.reset();
    for (auto* listener : {&m_dragFocus, &m_dragDrop, &m_dragModifierClientDestroy}) {
      if (listener->link.next != nullptr) {
        wl_list_remove(&listener->link);
      }
    }
    wl_list_remove(&m_requestCursor.link);
    wl_list_remove(&m_requestSetShape.link);
    wl_list_remove(&m_pointerFocusChange.link);
    wl_list_remove(&m_requestSetSelection.link);
    wl_list_remove(&m_requestSetPrimarySelection.link);
    wl_list_remove(&m_requestStartDrag.link);
    wl_list_remove(&m_startDrag.link);
    if (m_dragDestroy.link.next != nullptr) {
      wl_list_remove(&m_dragDestroy.link);
    }
  }

  void Seat::onDragFocus(wl_listener* listener, void* /*data*/) {
    Seat* self = wl_container_of(listener, self, m_dragFocus);
    self->handleDragFocus();
  }

  void Seat::onDragDrop(wl_listener* listener, void* /*data*/) {
    Seat* self = wl_container_of(listener, self, m_dragDrop);
    self->handleDragDrop();
  }

  void Seat::onDragModifierClientDestroy(wl_listener* listener, void* /*data*/) {
    Seat* self = wl_container_of(listener, self, m_dragModifierClientDestroy);
    self->handleDragModifierClientDestroy();
  }

  void Seat::handleDragFocus() {
    const auto* drag = pointerDrag(m_seat);
    updateDragModifierClient(drag != nullptr ? drag->focus_client : nullptr);
    notifyPointerModifiers();
  }

  void Seat::handleDragDrop() {
    finishShelfDrag(true);
    updateDragModifierClient(nullptr);
  }

  void Seat::finishShelfDrag(bool dropped) {
    if (!m_shelfKinds) return;
    m_shelfKinds = 0;
    if (!m_shelfAnnounced) return;
    m_shelfAnnounced = false;
    auto* drag = m_seat->drag;
    auto* keyboard = wlr_seat_get_keyboard(m_seat);
    const bool alt = keyboard && (wlr_keyboard_get_modifiers(keyboard) & WLR_MODIFIER_ALT) != 0;
    if (auto* shell = m_context.parts.desktopShell.get()) {
      shell->sendDragEnded(
          m_shelfId, dropped && !m_context.model.session.locked(), alt,
          drag && drag->seat_client ? drag->seat_client->client : nullptr
      );
    }
  }

  void Seat::updateShelfDrag() {
    if (!m_shelfKinds) return;
    auto* drag = pointerDrag(m_seat);
    if (drag == nullptr || m_context.model.session.locked() || !m_context.parts.desktopShell.get()) {
      finishShelfDrag(false);
      return;
    }
    const auto* cursor = m_context.parts.cursor->wlr();
    const auto* out = m_context.model.screens.at(cursor->x, cursor->y);
    const char* name = out ? out->wlr()->name : "";
    const bool same = m_shelfAnnounced && m_shelfOutput == name;
    bool right = false;
    if (out) {
      const auto box = out->layoutBox();
      const auto dx = cursor->x - (box.x + box.width * .5);
      right = same && std::abs(dx) < 8 ? m_shelfRight : dx >= 0;
    }
    if (same && right == m_shelfRight) return;
    m_shelfOutput = name;
    m_shelfRight = right;
    m_shelfAnnounced = m_context.parts.desktopShell->sendDragLocation(
        m_shelfId, name, right, m_shelfKinds, drag->seat_client ? drag->seat_client->client : nullptr
    );
    if (!m_shelfAnnounced) m_shelfKinds = 0;
  }

  void Seat::handleDragModifierClientDestroy() {
    wl_list_remove(&m_dragModifierClientDestroy.link);
    m_dragModifierClientDestroy.link = {};
    m_dragModifierClient = nullptr;
  }

  void Seat::updateDragModifierClient(wlr_seat_client* client) {
    if (m_dragModifierClient == client) {
      return;
    }
    if (m_dragModifierClient != nullptr) {
      wl_list_remove(&m_dragModifierClientDestroy.link);
      m_dragModifierClientDestroy.link = {};
      sendPointerModifiers(m_dragModifierClient, true);
    }
    m_dragModifierClient = client;
    if (client != nullptr) {
      m_dragModifierClientDestroy.notify = onDragModifierClientDestroy;
      wl_signal_add(&client->events.destroy, &m_dragModifierClientDestroy);
    }
  }

  void Seat::applyConfig() {
    const bool enabled = inputSettings().middleClickPaste;
    if (enabled == m_primarySelectionEnabled) {
      return;
    }

    m_primarySelectionEnabled = enabled;
    if (!enabled && m_seat->primary_selection_source != nullptr) {
      wlr_seat_set_primary_selection(m_seat, nullptr, wl_display_next_serial(m_context.model.device.display()));
    }
  }

  wlr_keyboard* Seat::keyboard() const {
    wlr_keyboard* keyboard = wlr_seat_get_keyboard(m_seat);
    return keyboard != m_standIn.get() ? keyboard : nullptr;
  }

  void Seat::setKeyboard(wlr_keyboard* keyboard) {
    if (keyboard == nullptr && m_standIn->keymap != nullptr) {
      keyboard = m_standIn.get();
    }
    wlr_seat_set_keyboard(m_seat, keyboard);
  }

  void Seat::applyKeymap() {
    const InputSettings::Keyboard& settings = inputSettings().keyboard;
    xkb_keymap* keymap =
        m_context.keyboards.compileKeymap(resolveXkbNames(settings, nullptr, m_context.keyboards.systemKeymap()));
    if (keymap == nullptr) {
      keymap = m_context.keyboards.compileKeymap({}); // a layout that does not exist: any keymap keeps the apps running
    }
    if (keymap != nullptr && !wlr_keyboard_keymaps_match(m_standIn->keymap, keymap)) {
      wlr_keyboard_set_keymap(m_standIn.get(), keymap);
    }
    xkb_keymap_unref(keymap);
    wlr_keyboard_set_repeat_info(m_standIn.get(), settings.repeatRate, settings.repeatDelay);
  }

  // Pointer and keyboard stay advertised with no device: a client binds wl_keyboard only after the capability
  // appears, so a keyboard that comes later would lose its first key to that round trip. The protocol promises a keymap
  // with every wl_keyboard, and Chromium crashes at its first window without one: m_standIn has it until a device does.
  void Seat::updateCapabilities(bool hasTouch) {
    uint32_t caps = WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD;
    if (hasTouch) {
      caps |= WL_SEAT_CAPABILITY_TOUCH;
    }
    wlr_seat_set_capabilities(m_seat, caps);
  }

  void Seat::onRequestCursor(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_requestCursor);
    self->handleRequestCursor(data);
  }

  void Seat::onRequestSetShape(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_requestSetShape);
    self->handleRequestSetShape(data);
  }

  void Seat::onPointerFocusChange(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_pointerFocusChange);
    self->handlePointerFocusChange(data);
  }

  void Seat::onRequestSetSelection(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_requestSetSelection);
    self->handleRequestSetSelection(data);
  }

  void Seat::onRequestSetPrimarySelection(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_requestSetPrimarySelection);
    self->handleRequestSetPrimarySelection(data);
  }

  void Seat::onRequestStartDrag(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_requestStartDrag);
    self->handleRequestStartDrag(data);
  }

  void Seat::onStartDrag(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_startDrag);
    self->handleStartDrag(data);
  }

  void Seat::onDragDestroy(wl_listener* listener, void* /*data*/) {
    Seat* self = wl_container_of(listener, self, m_dragDestroy);
    self->handleDragDestroy();
  }

  bool Seat::ownsPointerCursor(const wlr_seat_client* client) const {
    if (client == nullptr) {
      return false;
    }
    if (m_seat->pointer_state.focused_client == client) {
      return true;
    }
    // A native pointer drag clears ordinary pointer focus.
    const auto* drag = pointerDrag(m_seat);
    return drag != nullptr && drag->seat_client == client;
  }

  bool Seat::sentByAgent(uint32_t serial) const {
    return m_context.ports.agent->sent(serial);
  }

  void Seat::handleRequestCursor(void* data) {
    auto* event = static_cast<wlr_seat_pointer_request_set_cursor_event*>(data);
    if (sentByAgent(event->serial)) {
      return;
    }
    // Recorded even while the compositor owns the cursor, so ending that
    // override replays the client's cursor instead of making it resend one.
    if (ownsPointerCursor(event->seat_client)) {
      m_context.parts.cursor->setCursorSurface(
          event->surface, event->hotspot_x, event->hotspot_y, event->seat_client->client
      );
    }
  }

  void Seat::handleRequestSetShape(void* data) {
    auto* event = static_cast<wlr_cursor_shape_manager_v1_request_set_shape_event*>(data);
    if (sentByAgent(event->serial)) {
      return;
    }
    bool pointer = false;
    if (event->device_type == WLR_CURSOR_SHAPE_MANAGER_V1_DEVICE_TYPE_POINTER) {
      if (!ownsPointerCursor(event->seat_client)) {
        return;
      }
      pointer = true;
    } else if (event->device_type == WLR_CURSOR_SHAPE_MANAGER_V1_DEVICE_TYPE_TABLET_TOOL) {
      // The tool's focused surface is the acceptance check; there is no
      // pointer-focus client for a tablet cursor.
      if (event->tablet_tool == nullptr
          || event->tablet_tool->focused_surface == nullptr
          || wl_resource_get_client(event->tablet_tool->focused_surface->resource) != event->seat_client->client) {
        return;
      }
    } else {
      return;
    }

    const char* name = wlr_cursor_shape_v1_name(event->shape);
    if (name == nullptr) {
      return;
    }
    if (pointer) {
      m_context.parts.cursor->setCursorShape(name, event->seat_client->client);
    } else if (!m_context.parts.cursor->compositorOwnsCursor()) {
      m_context.parts.cursor->setXcursor(name);
    }
  }

  void Seat::handlePointerFocusChange(void* data) {
    auto* event = static_cast<wlr_seat_pointer_focus_change_event*>(data);
    if (event->old_surface != nullptr) {
      wlr_seat_client* oldClient =
          wlr_seat_client_for_wl_client(m_seat, wl_resource_get_client(event->old_surface->resource));
      if (oldClient != m_seat->pointer_state.focused_client) {
        sendPointerModifiers(oldClient, true);
      }
    }
    notifyPointerModifiers();
    m_context.parts.cursor->notePointerFocusChange(event->new_surface);
  }

  void Seat::notifyPointerModifiers(bool clear) {
    // Data drags clear ordinary pointer focus. Their current destination still
    // needs modifiers, without receiving keyboard focus or key events.
    const auto* drag = pointerDrag(m_seat);
    wlr_seat_client* client = drag != nullptr ? drag->focus_client : m_seat->pointer_state.focused_client;
    if (!clear && m_context.model.session.locked()) {
      wlr_surface* surface = drag != nullptr ? drag->focus : m_seat->pointer_state.focused_surface;
      if (surface == nullptr || wlr_session_lock_surface_v1_try_from_wlr_surface(surface) == nullptr) {
        return;
      }
    }
    sendPointerModifiers(client, clear);
  }

  bool Seat::cancelPointerDrag() {
    wlr_drag* drag = pointerDrag(m_seat);
    if (drag == nullptr || m_context.model.session.locked()) {
      return false;
    }
    // Either way wlroots frees the drag and gives the pointer and the keyboard back.
    if (drag->source != nullptr) {
      wlr_data_source_destroy(drag->source);
    } else {
      wlr_seat_pointer_end_grab(m_seat);
    }
    return true;
  }

  void Seat::sendPointerModifiers(wlr_seat_client* client, bool clear) {
    const bool capturing =
        m_context.parts.inputCapture != nullptr && (m_context.parts.inputCapture->capabilities() & 1U) != 0;
    if (capturing && !clear) {
      return;
    }
    wlr_keyboard* keyboard = wlr_seat_get_keyboard(m_seat);
    // wlroots sends the keyboard-focused client its modifiers, except during a drag, when it drops them all.
    const bool alreadySent =
        client == m_seat->keyboard_state.focused_client && (clear || pointerDrag(m_seat) == nullptr);
    if (client == nullptr
        || alreadySent
        || (!clear && (keyboard == nullptr || keyboard->keymap == nullptr))) {
      return;
    }
    // wl_keyboard.modifiers explicitly permits delivery without keyboard focus
    // to associate modifiers with pointer focus. Use the active keymap's XKB
    // masks (not WLR_MODIFIER_*), retaining locks and layout when leaving.
    // A reset must work after keyboard removal, and a lock-time leave must
    // not expose lock/layout state to the old normal client.
    wlr_keyboard_modifiers modifiers{};
    if (keyboard != nullptr
        && keyboard->keymap != nullptr
        && !capturing
        && !(clear && m_context.model.session.locked())) {
      modifiers = keyboard->modifiers;
    }
    const uint32_t serial = wlr_seat_client_next_serial(client);
    wl_resource* resource = nullptr;
    wl_resource_for_each(resource, &client->keyboards) {
      // A keyboard resource can outlive the seat's keyboard capability.
      if (wl_resource_get_user_data(resource) != nullptr) {
        wl_keyboard_send_modifiers(
            resource, serial, clear ? 0 : modifiers.depressed, clear ? 0 : modifiers.latched, modifiers.locked,
            modifiers.group
        );
      }
    }
  }

  void Seat::handleRequestSetSelection(void* data) {
    auto* event = static_cast<wlr_seat_request_set_selection_event*>(data);
    if (m_toplevelDrags->rejectSelection(event->source)) {
      return;
    }
    if (sentByAgent(event->serial)) {
      m_context.above.agentFocus->copied(event->source);
    } else {
      wlr_seat_set_selection(m_seat, event->source, event->serial);
    }
  }

  void Seat::handleRequestSetPrimarySelection(void* data) {
    auto* event = static_cast<wlr_seat_request_set_primary_selection_event*>(data);
    if (!m_primarySelectionEnabled || sentByAgent(event->serial)) {
      return;
    }
    wlr_seat_set_primary_selection(m_seat, event->source, event->serial);
  }

  void Seat::handleRequestStartDrag(void* data) {
    auto* event = static_cast<wlr_seat_request_start_drag_event*>(data);
    if (wlr_seat_validate_pointer_grab_serial(m_seat, event->origin, event->serial)) {
      wlr_seat_start_pointer_drag(m_seat, event->drag, event->serial);
      return;
    }
    wlr_data_source_destroy(event->drag->source);
  }

  void Seat::handleStartDrag(void* data) {
    auto* drag = static_cast<wlr_drag*>(data);
    updateDragModifierClient(nullptr);
    for (auto* listener : {&m_dragFocus, &m_dragDrop}) {
      if (listener->link.next != nullptr) {
        wl_list_remove(&listener->link);
        listener->link = {};
      }
    }
    if (m_dragDestroy.link.next != nullptr) {
      wl_list_remove(&m_dragDestroy.link);
    }
    m_dragDestroy.notify = onDragDestroy;
    wl_signal_add(&drag->events.destroy, &m_dragDestroy);
    m_dragFocus.notify = onDragFocus;
    wl_signal_add(&drag->events.focus, &m_dragFocus);
    m_dragDrop.notify = onDragDrop;
    wl_signal_add(&drag->events.drop, &m_dragDrop);
    updateDragModifierClient(pointerDrag(m_seat) != nullptr ? drag->focus_client : nullptr);
    notifyPointerModifiers();
    if (pointerDrag(m_seat)
        && drag->source
        && !m_context.model.session.locked()
        && m_context.parts.desktopShell.get()) {
      const auto& types = drag->source->mime_types;
      auto** names = static_cast<char**>(types.data);
      for (size_t i = 0; i < types.size / sizeof(char*); ++i) {
        const std::string_view type(names[i]);
        if (type == uri::kUriListMime) m_shelfKinds |= 1;
        if (type == "text/plain" || type == "text/plain;charset=utf-8" || type == "UTF8_STRING") m_shelfKinds |= 2;
        if (type == "image/png" || type == "image/jpeg" || type == "image/webp") m_shelfKinds |= 4;
      }
      if (++m_shelfId == 0) ++m_shelfId;
    }
    m_context.parts.cursor->handleDataDragStarted();
    m_toplevelDrags->start(drag);
    if (drag->icon == nullptr) {
      return;
    }
    // Scene node is destroyed with the icon; no extra listener needed.
    wlr_scene_drag_icon_create(m_context.model.layers.dragIcon(), drag->icon);
    wlr_scene_node_set_position(
        &m_context.model.layers.dragIcon()->node, static_cast<int>(m_context.parts.cursor->wlr()->x),
        static_cast<int>(m_context.parts.cursor->wlr()->y)
    );
  }

  void Seat::handleDragDestroy() {
    finishShelfDrag(false);
    updateDragModifierClient(nullptr);
    wl_list_remove(&m_dragFocus.link);
    m_dragFocus.link = {};
    wl_list_remove(&m_dragDrop.link);
    m_dragDrop.link = {};
    wl_list_remove(&m_dragDestroy.link);
    m_dragDestroy.link.next = nullptr;
    m_dragDestroy.link.prev = nullptr;
    m_toplevelDrags->finish();
    m_context.parts.cursor->handleDataDragEnded();
    m_context.focus.restoreActivatedViewKeyboardFocus();
  }

} // namespace andromeda
