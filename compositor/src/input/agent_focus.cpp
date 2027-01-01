#include "input/agent_focus.h"

#include "core/agent_session.h"
#include "core/event_time.h"
#include "core/render_device.h"
#include "input/seat.h"
#include "input/text_typing.h"
#include "input/typed_run.h"
#include "model/model_context.h"
#include "model/model_ports.h"
#include "policy/policy_context.h"
#include "view/view.h"
#include "wlr.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <array>
#include <ranges>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace andromeda {

  namespace {
    constexpr size_t kMaxSerials = 512;
    // X11 moved its focus this long ago at most, or it may have lost it again.
    constexpr uint64_t kX11FreshMs = 1000;
    constexpr double kNotchDistance = 15.0;
    constexpr int kNotchSteps = 120;

    template <typename Send> void toEach(wl_list& resources, Send send) {
      wl_resource* resource = nullptr;
      wl_resource_for_each(resource, &resources) {
        // One that outlived the seat's capability is inert.
        if (wl_resource_get_user_data(resource) != nullptr) {
          send(resource);
        }
      }
    }

    void sendFrame(wlr_seat_client* client) {
      toEach(client->pointers, [](wl_resource* pointer) {
        if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION) {
          wl_pointer_send_frame(pointer);
        }
      });
    }

    void sendKeyboardLeave(wlr_seat_client* client, uint32_t serial, wlr_surface* surface) {
      toEach(client->keyboards, [&](wl_resource* keyboard) {
        wl_keyboard_send_leave(keyboard, serial, surface->resource);
      });
    }

    wl_client* ownerOf(const wlr_surface* surface) {
      return surface != nullptr && surface->resource != nullptr ? wl_resource_get_client(surface->resource) : nullptr;
    }

    wlr_xwayland_surface* x11Of(wlr_surface* surface) {
      return surface != nullptr ? wlr_xwayland_surface_try_from_wlr_surface(surface) : nullptr;
    }

    xkb_mod_mask_t maskOf(xkb_keymap* keymap, xkb_keysym_t modifier) {
      const char* name = nullptr;
      switch (modifier) {
      case XKB_KEY_Shift_L:
        name = XKB_MOD_NAME_SHIFT;
        break;
      case XKB_KEY_Control_L:
        name = XKB_MOD_NAME_CTRL;
        break;
      case XKB_KEY_Alt_L:
        name = XKB_MOD_NAME_ALT;
        break;
      case XKB_KEY_Super_L:
        name = XKB_MOD_NAME_LOGO;
        break;
      default:
        return 0;
      }
      const xkb_mod_index_t index = xkb_keymap_mod_get_index(keymap, name);
      return index != XKB_MOD_INVALID ? xkb_mod_mask_t{1} << index : 0;
    }
  } // namespace

  AgentFocus::AgentFocus(const PolicyContext& context)
      : m_context(context), m_clipboard(context, [this] { offerClipboard(); }), m_users(context.model.device.display()) {
    m_keyboard.destroy.notify = onKeyboardDestroy;
    m_pointer.destroy.notify = onPointerDestroy;
    wl_list_init(&m_keyboard.destroy.link);
    wl_list_init(&m_pointer.destroy.link);
    m_hook = std::make_unique<wlr_seat_second_focus>(wlr_seat_second_focus{
        .seat_enters = onSeatEnters,
        .user_acts = onUserActs,
        .holds_pointer = holdsPointer,
        .sent_serial = [](uint32_t serial, void* data) { return static_cast<AgentFocus*>(data)->sent(serial); },
        .data = this,
    });
    wlr_seat_set_second_focus(m_hook.get());
    m_context.ports.agent = this;
  }

  AgentFocus::~AgentFocus() {
    leave(true);
    wlr_seat_set_second_focus(nullptr);
    m_context.ports.agent = &noAgent();
  }

  void AgentFocus::watch(Watch& watch, wlr_surface* surface) {
    wl_list_remove(&watch.destroy.link);
    wl_list_init(&watch.destroy.link);
    watch.surface = surface;
    if (surface != nullptr) {
      wl_signal_add(&surface->events.destroy, &watch.destroy);
    }
  }

  void AgentFocus::onKeyboardDestroy(wl_listener* listener, void* /*data*/) {
    AgentFocus* self = wl_container_of(listener, self, m_keyboard.destroy); // NOLINT(modernize-use-auto)
    self->leaveKeyboard();
  }

  void AgentFocus::onPointerDestroy(wl_listener* listener, void* /*data*/) {
    AgentFocus* self = wl_container_of(listener, self, m_pointer.destroy); // NOLINT(modernize-use-auto)
    self->leavePointer();
  }

  void AgentFocus::onSeatEnters(wlr_surface* surface, bool keyboard, void* data) {
    auto* self = static_cast<AgentFocus*>(data);
    wl_client* pointed = ownerOf(self->m_pointer.surface);
    if (!keyboard && pointed != nullptr && pointed == ownerOf(surface)) {
      if (self->m_buttons.empty()) {
        self->leavePointer();
      } else {
        // The user's pointer gets there once the agent's gesture is over.
        self->m_borrowed = true;
      }
    }
    wl_client* typed = ownerOf(self->m_keyboard.surface);
    if (keyboard
        && typed != nullptr
        && (typed == ownerOf(surface) || typed == ownerOf(self->seat()->keyboard_state.focused_surface))) {
      self->leaveKeyboard(surface);
    }
  }

  void AgentFocus::onUserActs(wlr_seat_client* client, wlr_surface* surface, void* data) {
    // On a desktop of its own the seat is the agent's.
    if (agentSession()) {
      return;
    }
    auto* self = static_cast<AgentFocus*>(data);
    self->m_userClient = client->client;
    self->m_userActedMs = monotonicNowMsec();
    if (ownerOf(self->m_pointer.surface) == client->client) {
      self->leavePointer();
    }
    if (ownerOf(self->m_keyboard.surface) == client->client) {
      self->leaveKeyboard();
    }
    if (View* view = surface != nullptr ? View::fromSurface(wlr_surface_get_root_surface(surface)) : nullptr) {
      view->noteUserAction();
    }
  }

  bool AgentFocus::holdsPointer(wlr_seat_client* client, void* data) {
    const auto* self = static_cast<const AgentFocus*>(data);
    return !self->m_buttons.empty() && ownerOf(self->m_pointer.surface) == client->client;
  }

  std::string_view AgentFocus::keptByUser(wlr_seat_client* client, wlr_surface* root) const {
    if (client->client == m_userClient
        && monotonicNowMsec() - m_userActedMs < static_cast<uint64_t>(kUserQuietMs)) {
      return "the user is using this app now";
    }
    const wlr_seat& user = *seat();
    if ((user.drag != nullptr && user.drag->seat_client == client)
        || (user.pointer_state.focused_client == client && user.pointer_state.button_count > 0)) {
      return "the user holds a mouse button in this app now";
    }
    if (user.keyboard_state.focused_client != client) {
      return {};
    }
    const wlr_keyboard* keyboard = wlr_seat_get_keyboard(seat());
    if (keyboard != nullptr && keyboard->num_keycodes > 0) {
      return "the user holds a key in this app now";
    }
    // X11 has one focus for all its apps, and moves it too late for the user's next key.
    if (x11Of(root) != nullptr && user.keyboard_state.focused_surface != root) {
      return "the user is in another X11 window now";
    }
    return {};
  }

  wlr_seat* AgentFocus::seat() const { return m_context.parts.seat->wlr(); }

  wlr_seat_client* AgentFocus::clientOf(const wlr_surface* surface) const {
    wl_client* owner = ownerOf(surface);
    return owner != nullptr ? wlr_seat_client_for_wl_client(seat(), owner) : nullptr;
  }

  bool AgentFocus::drives(const wlr_surface* surface) const {
    wl_client* owner = ownerOf(surface);
    return owner != nullptr && (owner == ownerOf(m_keyboard.surface) || owner == ownerOf(m_pointer.surface));
  }

  bool AgentFocus::typesInX11() const { return x11Of(m_keyboard.surface) != nullptr; }

  bool AgentFocus::sent(uint32_t serial) const {
    return std::ranges::any_of(m_serials, [serial](const Serials& range) {
      return serial >= range.first && serial <= range.last;
    });
  }

  uint32_t AgentFocus::nextSerial(wlr_seat_client* client) {
    const uint32_t serial = wlr_seat_client_next_serial(client);
    if (!m_serials.empty() && m_serials.back().last + 1 == serial) {
      m_serials.back().last = serial;
    } else {
      if (m_serials.size() == kMaxSerials) {
        m_serials.erase(m_serials.begin());
      }
      m_serials.push_back({.first = serial, .last = serial});
    }
    return serial;
  }

  std::expected<AgentFocus::Taken, std::string_view> AgentFocus::take(View& view, std::string_view agent, bool typing) {
    wlr_surface* root = view.rootSurface();
    wlr_seat_client* client = clientOf(root);
    if (client == nullptr) {
      return std::unexpected("this window takes no input");
    }
    if (const std::string_view kept = keptByUser(client, root); !kept.empty()) {
      return std::unexpected(kept);
    }
    if (m_agent != agent) {
      leave(true);
      m_agent = agent;
    }
    wlr_xwayland_surface* x11 = x11Of(root);
    const bool fresh = m_keyboard.surface != root;
    if (fresh) {
      const std::optional<bool> aside = setClipboardAside(root);
      if (!aside) {
        return std::unexpected("the user's clipboard comes from this app and could not be set aside");
      }
      if (!*aside) {
        return Taken::Settle;
      }
      leavePointer();
      leaveKeyboard();
      if (x11 != nullptr && !m_clipboard.enterX11()) {
        return std::unexpected("X11 is not ready");
      }
      wl_array none{};
      wl_array_init(&none);
      const wlr_seat_keyboard_state& user = seat()->keyboard_state;
      const bool shared = user.focused_client == client;
      if (!shared || user.focused_surface != root) {
        if (shared) {
          sendKeyboardLeave(client, nextSerial(client), user.focused_surface);
        }
        const uint32_t serial = nextSerial(client);
        toEach(client->keyboards, [&](wl_resource* keyboard) {
          wl_keyboard_send_enter(keyboard, serial, root->resource, &none);
        });
      }
      watch(m_keyboard, root);
      offerClipboard();
      view.setAgentWorks(true);
      sendModifiers(client, 0, layout());
    } else if (sharesKeyboard(view)) {
      // What the user copied elsewhere since then came here too.
      offerClipboard();
    }
    if (x11 != nullptr && (typing || fresh)) {
      const uint64_t age = monotonicNowMsec() - m_x11AskedMs;
      if (!typing || age < static_cast<uint64_t>(kX11SettleMs) || age > kX11FreshMs) {
        wlr_xwayland_surface_refocus(x11);
        m_x11AskedMs = monotonicNowMsec();
      } else {
        // An X11 menu can take the focus after any input, so the next keys ask again.
        m_x11AskedMs = 0;
        return Taken::Held;
      }
      if (typing) {
        return Taken::Settle;
      }
    }
    return fresh ? Taken::New : Taken::Held;
  }

  std::optional<bool> AgentFocus::setClipboardAside(wlr_surface* root) {
    // Within the time an input may take.
    constexpr int kCopyMs = 800;
    wlr_data_source* source = seat()->selection_source;
    const bool x11 = x11Of(root) != nullptr;
    if (source == nullptr
        || (x11 ? !wlr_xwayland_owns_selection(m_context.parts.xwayland->wlr())
                : wlr_data_source_get_client(source) != ownerOf(root))) {
      m_users.cancel();
      m_usersFailed = false;
      return true;
    }
    if (std::exchange(m_usersFailed, false)) {
      return std::nullopt;
    }
    if (m_users.source() != source) {
      m_users.start(source, kCopyMs, [this](wlr_data_source* copy) {
        m_usersFailed = copy == nullptr;
        if (copy != nullptr) {
          wlr_seat_set_selection(seat(), copy, wl_display_next_serial(m_context.model.device.display()));
        }
      });
    }
    return false;
  }

  void AgentFocus::leave(bool forget) {
    leavePointer();
    leaveKeyboard();
    if (forget) {
      m_clipboard.take(nullptr);
      m_agent.clear();
    }
  }

  void AgentFocus::leaveKeyboard(const wlr_surface* next) {
    wlr_surface* surface = m_keyboard.surface;
    if (surface == nullptr) {
      return;
    }
    const bool shared = seat()->keyboard_state.focused_client != nullptr
        && ownerOf(seat()->keyboard_state.focused_surface) == ownerOf(surface);
    if (wlr_seat_client* client = clientOf(surface)) {
      if (m_mods != 0) {
        sendModifiers(client, 0, layout());
      }
      if (shared) {
        returnKeyboard(client, surface);
      } else {
        sendKeyboardLeave(client, nextSerial(client), surface);
      }
    }
    m_mods = 0;
    m_x11AskedMs = 0;
    watch(m_keyboard, nullptr);
    if (View* view = View::fromSurface(surface)) {
      view->setAgentWorks(false);
    }
    Xwayland* xwayland = m_context.parts.xwayland.get();
    if (xwayland != nullptr && xwayland->ownsSurface(surface)) {
      if (wlr_xwayland_surface* x11 = x11Of(surface)) {
        // The user's own activation of a window that is on record as focused does nothing.
        if (surface == next || shared) {
          wlr_xwayland_surface_refocus(x11);
        } else {
          wlr_xwayland_surface_activate(x11, false);
        }
      }
      if (!shared) {
        xwayland->scheduleFocusClear();
      }
    }
    m_clipboard.leave();
    if (wlr_seat_client* client = shared ? clientOf(surface) : nullptr; client != nullptr && x11Of(surface) == nullptr) {
      wlr_seat_client_offer_selection(client, seat()->selection_source);
    }
    if (seat()->pointer_state.focused_client != nullptr
        && ownerOf(seat()->pointer_state.focused_surface) == ownerOf(surface)) {
      m_context.parts.seat->notifyPointerModifiers();
    }
  }

  // The app hears the user's own serials again, so what they do next counts as theirs.
  void AgentFocus::returnKeyboard(wlr_seat_client* client, wlr_surface* surface) {
    wlr_surface* user = seat()->keyboard_state.focused_surface;
    if (user != surface) {
      sendKeyboardLeave(client, nextSerial(client), surface);
      wl_array none{};
      wl_array_init(&none);
      const uint32_t serial = wlr_seat_client_next_serial(client);
      toEach(client->keyboards, [&](wl_resource* keyboard) {
        wl_keyboard_send_enter(keyboard, serial, user->resource, &none);
      });
    }
    const wlr_keyboard* keyboard = wlr_seat_get_keyboard(seat());
    if (keyboard == nullptr) {
      return;
    }
    const uint32_t serial = wlr_seat_client_next_serial(client);
    toEach(client->keyboards, [&](wl_resource* resource) {
      wl_keyboard_send_modifiers(
          resource, serial, keyboard->modifiers.depressed, keyboard->modifiers.latched, keyboard->modifiers.locked,
          keyboard->modifiers.group
      );
    });
  }

  void AgentFocus::copied(wlr_data_source* source) {
    if (m_keyboard.surface == nullptr) {
      // The agent left while the app copied.
      if (source != nullptr) {
        wlr_data_source_destroy(source);
      }
      return;
    }
    m_clipboard.take(source);
    offerClipboard();
  }

  void AgentFocus::offerClipboard() {
    wlr_seat_client* client = clientOf(m_keyboard.surface);
    if (client != nullptr && x11Of(m_keyboard.surface) == nullptr) {
      m_clipboard.offerTo(client);
    }
  }

  bool AgentFocus::sharesKeyboard(const View& view) const {
    const wlr_seat_client* client = clientOf(view.rootSurface());
    return client != nullptr && seat()->keyboard_state.focused_client == client;
  }

  void AgentFocus::sendEnter(wlr_seat_client* client, uint32_t serial, wlr_surface* surface, double sx, double sy) {
    toEach(client->pointers, [&](wl_resource* pointer) {
      wl_pointer_send_enter(pointer, serial, surface->resource, wl_fixed_from_double(sx), wl_fixed_from_double(sy));
    });
    sendFrame(client);
  }

  void AgentFocus::sendLeave(wlr_seat_client* client, wlr_surface* surface) {
    const uint32_t serial = nextSerial(client);
    toEach(client->pointers, [&](wl_resource* pointer) { wl_pointer_send_leave(pointer, serial, surface->resource); });
    sendFrame(client);
  }

  std::expected<void, std::string_view> AgentFocus::pointAt(View& view, double x, double y) {
    double sx = x;
    double sy = y;
    wlr_surface* target = nullptr;
    if (wlr_xdg_toplevel* toplevel = view.toplevel()) {
      const wlr_box& geometry = toplevel->base->geometry;
      target = wlr_xdg_surface_surface_at(toplevel->base, x + geometry.x, y + geometry.y, &sx, &sy);
    } else if (wlr_surface* root = view.rootSurface()) {
      const double scale = m_context.parts.xwayland != nullptr ? m_context.parts.xwayland->surfaceScale(root) : 1.0;
      target = wlr_surface_surface_at(root, x * scale, y * scale, &sx, &sy);
    }
    wlr_seat_client* client = clientOf(target);
    if (client == nullptr) {
      return std::unexpected("this place of the window takes no input");
    }
    m_x = sx;
    m_y = sy;
    if (m_pointer.surface == target) {
      pointBy(0, 0);
      return {};
    }
    leavePointer();
    const wlr_seat_pointer_state& user = seat()->pointer_state;
    m_borrowed = user.focused_client == client;
    if (m_borrowed) {
      sendLeave(client, user.focused_surface);
    }
    watch(m_pointer, target);
    sendEnter(client, nextSerial(client), target, sx, sy);
    // Some toolkits take a place only from a motion.
    pointBy(0, 0);
    return {};
  }

  void AgentFocus::pointBy(double dx, double dy) {
    wlr_seat_client* client = clientOf(m_pointer.surface);
    if (client == nullptr) {
      return;
    }
    m_x += dx;
    m_y += dy;
    const uint32_t time = monotonicMsec();
    toEach(client->pointers, [&](wl_resource* pointer) {
      wl_pointer_send_motion(pointer, time, wl_fixed_from_double(m_x), wl_fixed_from_double(m_y));
    });
    sendFrame(client);
  }

  void AgentFocus::button(uint32_t button, bool pressed) {
    wlr_seat_client* client = clientOf(m_pointer.surface);
    if (client == nullptr || std::ranges::contains(m_buttons, button) == pressed) {
      return;
    }
    if (pressed) {
      m_buttons.push_back(button);
    } else {
      std::erase(m_buttons, button);
    }
    const uint32_t serial = nextSerial(client);
    const uint32_t time = monotonicMsec();
    toEach(client->pointers, [&](wl_resource* pointer) {
      wl_pointer_send_button(
          pointer, serial, time, button, pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED
      );
    });
    sendFrame(client);
  }

  void AgentFocus::wheel(bool vertical, int notches) {
    wlr_seat_client* client = clientOf(m_pointer.surface);
    if (client == nullptr || notches == 0) {
      return;
    }
    const uint32_t axis = vertical ? WL_POINTER_AXIS_VERTICAL_SCROLL : WL_POINTER_AXIS_HORIZONTAL_SCROLL;
    const int step = notches > 0 ? 1 : -1;
    // One event a notch, as a wheel sends them: an X11 toolkit drops the first event after the pointer came.
    for (int notch = 0; notch != notches; notch += step) {
      const uint32_t time = monotonicMsec();
      toEach(client->pointers, [&](wl_resource* pointer) {
        const int version = wl_resource_get_version(pointer);
        if (version >= WL_POINTER_AXIS_SOURCE_SINCE_VERSION) {
          wl_pointer_send_axis_source(pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
        }
        if (version >= WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION) {
          wl_pointer_send_axis_relative_direction(pointer, axis, WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
        }
        if (version >= WL_POINTER_AXIS_VALUE120_SINCE_VERSION) {
          wl_pointer_send_axis_value120(pointer, axis, step * kNotchSteps);
        } else if (version >= WL_POINTER_AXIS_DISCRETE_SINCE_VERSION) {
          wl_pointer_send_axis_discrete(pointer, axis, step);
        }
        wl_pointer_send_axis(pointer, time, axis, wl_fixed_from_double(step * kNotchDistance));
      });
      sendFrame(client);
    }
  }

  void AgentFocus::rest() {
    if (m_borrowed) {
      leavePointer();
    }
  }

  void AgentFocus::leavePointer() {
    wlr_surface* surface = m_pointer.surface;
    if (surface == nullptr) {
      return;
    }
    for (const uint32_t held : std::vector<uint32_t>(m_buttons)) {
      button(held, false);
    }
    m_buttons.clear();
    const bool borrowed = std::exchange(m_borrowed, false);
    wlr_seat_client* client = clientOf(surface);
    if (client != nullptr) {
      sendLeave(client, surface);
    }
    watch(m_pointer, nullptr);
    const wlr_seat_pointer_state& user = seat()->pointer_state;
    if (borrowed && client != nullptr && user.focused_client == client && user.focused_surface != nullptr) {
      // The user's own serial: the cursor the app sets in answer to it is theirs.
      sendEnter(client, wlr_seat_client_next_serial(client), user.focused_surface, user.sx, user.sy);
    }
  }

  xkb_layout_index_t AgentFocus::layout() const {
    const wlr_keyboard* keyboard = wlr_seat_get_keyboard(seat());
    return keyboard != nullptr && keyboard->xkb_state != nullptr
        ? xkb_state_serialize_layout(keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE)
        : 0;
  }

  void AgentFocus::sendModifiers(wlr_seat_client* client, xkb_mod_mask_t mods, xkb_layout_index_t layout) {
    const uint32_t serial = nextSerial(client);
    toEach(client->keyboards, [&](wl_resource* keyboard) {
      wl_keyboard_send_modifiers(keyboard, serial, mods, 0, 0, layout);
    });
  }

  void AgentFocus::sendKey(wlr_seat_client* client, uint32_t keycode, uint32_t state) {
    const uint32_t serial = nextSerial(client);
    const uint32_t time = monotonicMsec();
    toEach(client->keyboards, [&](wl_resource* keyboard) {
      wl_keyboard_send_key(keyboard, serial, time, keycode, state);
    });
  }

  void AgentFocus::modifiers(const std::vector<xkb_keysym_t>& keys, bool pressed) {
    wlr_seat_client* client = clientOf(m_keyboard.surface);
    const wlr_keyboard* keyboard = wlr_seat_get_keyboard(seat());
    if (client == nullptr || keyboard == nullptr || keyboard->keymap == nullptr) {
      return;
    }
    for (const xkb_keysym_t key : keys) {
      if (const std::optional<TypedKey> found = keyForKeysym(keyboard->keymap, 0, key)) {
        sendKey(client, found->keycode, pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
      }
      const xkb_mod_mask_t mask = maskOf(keyboard->keymap, key);
      m_mods = pressed ? m_mods | mask : m_mods & ~mask;
      sendModifiers(client, m_mods, layout());
    }
  }

  bool AgentFocus::press(xkb_keysym_t key, uint32_t count) {
    wlr_seat_client* client = clientOf(m_keyboard.surface);
    const wlr_keyboard* keyboard = wlr_seat_get_keyboard(seat());
    if (client == nullptr || keyboard == nullptr || keyboard->keymap == nullptr) {
      return false;
    }
    xkb_layout_index_t group = layout();
    std::optional<TypedKey> found = keyForKeysym(keyboard->keymap, group, key);
    if (!found && group != 0) {
      group = 0;
      found = keyForKeysym(keyboard->keymap, group, key);
    }
    if (!found) {
      return false;
    }
    const bool own = found->mods != 0 || group != layout();
    if (own) {
      sendModifiers(client, m_mods | found->mods, group);
    }
    for (uint32_t i = 0; i < count; ++i) {
      sendKey(client, found->keycode, WL_KEYBOARD_KEY_STATE_PRESSED);
      sendKey(client, found->keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
    }
    if (own) {
      sendModifiers(client, m_mods, layout());
    }
    return true;
  }

  size_t AgentFocus::type(std::string_view text) {
    wlr_seat_client* client = clientOf(m_keyboard.surface);
    const wlr_keyboard* keyboard = wlr_seat_get_keyboard(seat());
    if (client == nullptr || keyboard == nullptr || keyboard->keymap == nullptr) {
      return characterCount(text);
    }
    // Xwayland applies a temporary keymap before it processes the keys, so an X11 window gets only what the layout has.
    const TypingPlan plan = planTyping(keyboard->keymap, layout(), text, x11Of(m_keyboard.surface) == nullptr);
    const TypingRoute route{
        .modifiers = [&](const wlr_keyboard_modifiers& mods) { sendModifiers(client, mods.depressed, mods.group); },
        .key = [&](uint32_t keycode, uint32_t state) { sendKey(client, keycode, state); },
    };
    size_t dropped = plan.dropped.size();
    for (const TypedRun& run : plan.runs) {
      if (!sendTypedRun(run, client, *keyboard, layout(), route)) {
        dropped += run.keys.size();
      }
    }
    sendModifiers(client, m_mods, layout());
    return dropped;
  }

} // namespace andromeda
