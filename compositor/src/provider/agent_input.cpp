#include "provider/agent_input.h"

#include "assist/assist_pointer.h"
#include "core/event_time.h"
#include "core/render_device.h"
#include "input/agent_focus.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "input/text_typing.h"
#include "model/model_context.h"
#include "policy/key_entry.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "protocols/key_names.h"
#include "provider/late_replies.h"
#include "provider/provider_port.h"
#include "seat/focus.h"
#include "seat/keyboard.h"
#include "seat/keyboards.h"
#include "core/agent_session.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <ctime>
#include <limits>
#include <linux/input-event-codes.h>
#include <ranges>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

extern "C" {
#include <wlr/interfaces/wlr_keyboard.h>
}

namespace andromeda {

  namespace {
    constexpr wlr_keyboard_impl kKeyboardImpl{.name = "andromeda-agent", .led_update = nullptr};

    constexpr uint32_t kSettleMs = 1000;
    constexpr uint32_t kMaxSettleMs = 8000;
    constexpr uint64_t kQuietMs = 200;
    // A call that waited longer lay in the socket while the desktop was frozen or the computer slept.
    constexpr uint64_t kMaxAgeMs = 1000;
    constexpr size_t kMaxText = 4000;
    constexpr uint32_t kMaxClicks = 3;
    constexpr uint32_t kMaxPresses = 50;
    constexpr int64_t kMaxNotches = 100;

    // An app starts drag and drop only after a few motions, and its target answers before the drop.
    constexpr int kDragTickMs = 16;
    constexpr int kDragMoves = 12;
    constexpr int kDragRests = 10;

    uint64_t bootMsec() {
      timespec now{};
      clock_gettime(CLOCK_BOOTTIME, &now);
      return static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000;
    }

    std::unexpected<idl::Error>
    refuse(idl::ErrorCode code, std::string message, std::string hint, std::string_view example) {
      return std::unexpected(idl::Error{code, std::move(message), std::move(hint), std::string(example)});
    }

    std::unexpected<idl::Error> invalid(std::string message, std::string_view example) {
      return refuse(idl::ErrorCode::InvalidArgument, std::move(message), "", example);
    }

    xkb_keysym_t keysymOf(key_names::Modifier modifier) {
      switch (modifier) {
      case key_names::Modifier::Shift:
        return XKB_KEY_Shift_L;
      case key_names::Modifier::Ctrl:
        return XKB_KEY_Control_L;
      case key_names::Modifier::Alt:
        return XKB_KEY_Alt_L;
      case key_names::Modifier::Super:
        return XKB_KEY_Super_L;
      }
      return XKB_KEY_NoSymbol;
    }

    struct Chord {
      std::vector<xkb_keysym_t> modifiers;
      xkb_keysym_t key = XKB_KEY_NoSymbol; // none when only modifiers were named
    };

    std::optional<Chord> parseChord(std::string_view text) {
      Chord chord;
      while (true) {
        // A trailing plus is the key itself, as in ctrl++.
        const size_t plus = text.size() > 1 ? text.find('+', 1) : std::string_view::npos;
        const std::string_view token = text.substr(0, plus);
        const std::optional<key_names::Modifier> modifier = key_names::modifier(token);
        if (modifier) {
          chord.modifiers.push_back(keysymOf(*modifier));
          if (plus == std::string_view::npos) {
            return chord;
          }
          text.remove_prefix(plus + 1);
          continue;
        }
        if (token.empty() || plus != std::string_view::npos) {
          return std::nullopt;
        }
        chord.key = token.size() == 1
            ? xkb_utf32_to_keysym(static_cast<unsigned char>(token.front()))
            : xkb_keysym_from_name(std::string(key_names::keysymName(token)).c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
        if (chord.key == XKB_KEY_NoSymbol) {
          return std::nullopt;
        }
        if (!chord.modifiers.empty()) {
          chord.key = xkb_keysym_to_lower(chord.key);
        }
        return chord;
      }
    }

    std::optional<uint32_t> buttonOf(std::string_view name) {
      return name == "left"  ? std::optional<uint32_t>(BTN_LEFT)
          : name == "right"  ? std::optional<uint32_t>(BTN_RIGHT)
          : name == "middle" ? std::optional<uint32_t>(BTN_MIDDLE)
                             : std::nullopt;
    }

    bool inWindow(const idl::WindowChanges& window, int64_t x, int64_t y) {
      const auto inside = [x, y](int64_t left, int64_t top, int64_t width, int64_t height) {
        return x >= left && y >= top && x < left + width && y < top + height;
      };
      return inside(0, 0, window.width, window.height)
          || std::ranges::any_of(window.popups, [&](const idl::PopupChange& popup) {
               return inside(popup.x, popup.y, popup.width, popup.height);
             });
    }

    std::vector<std::string> idsOf(const std::vector<idl::Window>& windows) {
      std::vector<std::string> ids;
      ids.reserve(windows.size());
      for (const idl::Window& window : windows) {
        ids.push_back(window.id.value);
      }
      return ids;
    }
  } // namespace

  void AgentInput::KeyboardDeleter::operator()(wlr_keyboard* keyboard) const {
    wlr_keyboard_finish(keyboard);
    delete keyboard;
  }

  AgentInput::~AgentInput() {
    for (wl_event_source* timer : {m_timer, m_dragTimer, m_laterTimer}) {
      if (timer != nullptr) {
        wl_event_source_remove(timer);
      }
    }
  }

  AssistPointer& AgentInput::pointer() { return m_context.policy().requests.assistPointer(); }

  // The only keyboard of this desktop, so it is the one the server types on.
  Keyboard* AgentInput::keyboard() {
    const PolicyContext& policy = m_context.policy();
    if (m_keyboard == nullptr) {
      auto* keyboard = new wlr_keyboard{};
      wlr_keyboard_init(keyboard, &kKeyboardImpl, "Andromeda agent keyboard");
      m_keyboard.reset(keyboard);
      policy.keyboards.add(&keyboard->base);
      policy.requests.updateSeatCapabilities();
    }
    return policy.keyboards.synthetic();
  }

  std::expected<AgentInput::Admitted, idl::Error> AgentInput::admit(
      const idl::Id& id, int64_t rev, int64_t sentMs, const std::optional<uint32_t>& settleMs,
      const std::optional<std::string>& agent, bool typing, std::string_view example
  ) {
    const PolicyContext& policy = m_context.policy();
    AgentFocus* own = focus();
    if (!agentSession() && (own == nullptr || !agent || agent->empty())) {
      return refuse(idl::ErrorCode::InvalidArgument, "input in the user's windows names its agent", "", example);
    }
    if (m_drag || m_later) {
      return refuse(idl::ErrorCode::Conflict, "another input is still going on", "wait for its answer", example);
    }
    if (settleMs.value_or(0) > kMaxSettleMs) {
      return invalid("settle_ms is over " + std::to_string(kMaxSettleMs), example);
    }
    const uint64_t now = bootMsec();
    if (sentMs < 0 || static_cast<uint64_t>(sentMs) > now || now - static_cast<uint64_t>(sentMs) > kMaxAgeMs) {
      return refuse(
          idl::ErrorCode::Cancelled, "the input came too late, so it was dropped", "look at the window again", example
      );
    }
    if (static_cast<uint64_t>(sentMs) <= m_stoppedMs) {
      return refuse(idl::ErrorCode::Cancelled, "the user stopped the agent", "", example);
    }
    const auto found = m_context.resolveWindow(id, example);
    if (!found) {
      return std::unexpected(found.error());
    }
    View& view = **found;
    if (rev < 0 || !view.placesHoldSince(static_cast<uint64_t>(rev))) {
      return refuse(
          idl::ErrorCode::Conflict, "stale: the window's size, menus or dialogs changed since that look",
          "look at the window again and use its new rev", example
      );
    }
    if (view.blocked()) {
      return refuse(
          idl::ErrorCode::Conflict, "a dialog of this window is open and takes its input", "list the windows", example
      );
    }
    // Before the focus moves, so a private window is not even raised.
    if (const auto seen = observeWindow(policy.model, view, 0, example); !seen) {
      return std::unexpected(seen.error());
    }
    bool refocus = false;
    if (own != nullptr) {
      const auto taken = own->take(view, *agent, typing);
      if (!taken) {
        return refuse(
            idl::ErrorCode::Conflict, "user_active: " + std::string(taken.error()),
            "wait 3 seconds, look at the window again and go on, or work in another window", example
        );
      }
      if (*taken == AgentFocus::Taken::Settle) {
        return Admitted{.view = &view, .before = {}, .wait = {}, .later = true};
      }
      refocus = *taken == AgentFocus::Taken::New;
    } else if (seatFocusedWindow(policy) != &view) {
      refocus = true;
      if (auto ran = m_context.runBound(idl::window_focus::kBinds, view.extForeignIdentifier(), example); !ran) {
        return std::unexpected(ran.error());
      }
      if (seatFocusedWindow(policy) != &view) {
        return refuse(
            idl::ErrorCode::Conflict, "the window cannot take the focus now", "another window may hold it", example
        );
      }
    }
    auto before = observeWindow(policy.model, view, static_cast<uint64_t>(rev), example);
    if (!before) {
      return std::unexpected(std::move(before.error()));
    }
    // The user opens and closes windows of other apps meanwhile.
    const pid_t app = own != nullptr ? view.pid() : 0;
    Wait wait{
        .window = id.value,
        .rev = static_cast<uint64_t>(before->rev),
        .windows = idsOf(windowsOf(app)),
        .app = app,
        .settleMs = settleMs.value_or(kSettleMs),
        .deadlineMs = 0,
        .listChangedMs = 0,
        .unsure = refocus || before->quiet_ms < kQuietMs,
        .reply = {},
    };
    return Admitted{.view = &view, .before = std::move(*before), .wait = std::move(wait)};
  }

  void AgentInput::moveTo(double lx, double ly) {
    Cursor& cursor = *m_context.policy().parts.cursor;
    cursor.flushMotion();
    pointer().move(lx - cursor.wlr()->x, ly - cursor.wlr()->y);
    cursor.flushMotion();
  }

  std::vector<idl::Window> AgentInput::windowsOf(pid_t app) {
    std::vector<idl::Window> windows = m_context.windows();
    if (app > 0) {
      std::erase_if(windows, [&](const idl::Window& window) {
        const auto view = m_context.resolveWindow(window.id, idl::window_point::kExample);
        return !view || (*view)->pid() != app;
      });
    }
    return windows;
  }

  AgentFocus* AgentInput::focus() const { return agentSession() ? nullptr : m_context.policy().parts.agentFocus.get(); }

  void AgentInput::runLater(std::function<void()> call, idl::Reply reply) {
    if (m_laterTimer == nullptr) {
      m_laterTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_context.policy().model.device.display()), onLater, this);
    }
    if (m_laterTimer == nullptr) {
      reply(refuse(idl::ErrorCode::Unavailable, "the desktop is out of timers", "", idl::window_type::kExample));
      return;
    }
    m_later = Later{.call = std::move(call), .reply = std::move(reply)};
    wl_event_source_timer_update(m_laterTimer, AgentFocus::kX11SettleMs + 1);
  }

  int AgentInput::onLater(void* data) {
    auto* self = static_cast<AgentInput*>(data);
    if (std::optional<Later> later = std::exchange(self->m_later, std::nullopt)) {
      later->call();
    }
    return 0;
  }

  void AgentInput::stop() {
    m_stoppedMs = bootMsec();
    if (m_drag) {
      endDrag(false);
    }
    if (std::optional<Later> later = std::exchange(m_later, std::nullopt)) {
      later->reply(refuse(idl::ErrorCode::Cancelled, "the user stopped the agent", "", idl::window_type::kExample));
    }
    if (AgentFocus* own = focus()) {
      own->leave(true);
    }
  }

  void AgentInput::release(std::string_view agent) {
    if (const AgentFocus* own = focus(); own != nullptr && own->agent() == agent) {
      stop();
    }
  }

  void AgentInput::button(uint32_t button, bool pressed) {
    if (AgentFocus* own = focus()) {
      own->button(button, pressed);
    } else {
      pointer().button(button, pressed);
    }
  }

  void AgentInput::hold(const std::vector<xkb_keysym_t>& modifiers) {
    if (modifiers.empty()) {
      return;
    }
    if (AgentFocus* own = focus()) {
      own->modifiers(modifiers, true);
      return;
    }
    if (Keyboard* keys = keyboard()) {
      for (const xkb_keysym_t modifier : modifiers) {
        m_context.policy().keys.injectKeysym(*keys, modifier, WL_KEYBOARD_KEY_STATE_PRESSED);
      }
    }
  }

  void AgentInput::release(const std::vector<xkb_keysym_t>& modifiers) {
    if (modifiers.empty()) {
      return;
    }
    if (AgentFocus* own = focus()) {
      std::vector<xkb_keysym_t> reversed(modifiers.rbegin(), modifiers.rend());
      own->modifiers(reversed, false);
      return;
    }
    if (Keyboard* keys = keyboard()) {
      for (const xkb_keysym_t modifier : std::views::reverse(modifiers)) {
        m_context.policy().keys.injectKeysym(*keys, modifier, WL_KEYBOARD_KEY_STATE_RELEASED);
      }
    }
  }

  void AgentInput::point(const idl::window_point::Args& args, idl::Reply reply) {
    constexpr std::string_view example = idl::window_point::kExample;
    const bool click = args.kind == "click";
    const bool drag = args.kind == "drag";
    const bool scroll = args.kind == "scroll";
    const std::optional<uint32_t> button = buttonOf(args.button.value_or("left"));
    const uint32_t count = args.count.value_or(1);
    const std::optional<Chord> with = args.with ? parseChord(*args.with) : std::optional<Chord>(Chord{});
    const int64_t right = args.right.value_or(0);
    const int64_t down = args.down.value_or(0);
    if (!click && !drag && !scroll && args.kind != "move") {
      reply(invalid("kind is click, drag, scroll or move", example));
      return;
    }
    if (!button || count < 1 || count > kMaxClicks || !with || with->key != XKB_KEY_NoSymbol) {
      reply(invalid("button is left, right or middle, count is 1 to 3, and with names only modifiers", example));
      return;
    }
    if (drag && (!args.to_x || !args.to_y)) {
      reply(invalid("a drag needs to_x and to_y", example));
      return;
    }
    if (scroll && ((right == 0 && down == 0) || std::max(std::abs(right), std::abs(down)) > kMaxNotches)) {
      reply(invalid("a scroll needs right or down, at most 100 notches", example));
      return;
    }
    AgentFocus* own = focus();
    auto admitted =
        admit(args.id, args.rev, args.sent_ms, args.settle_ms, args.agent, !with->modifiers.empty(), example);
    if (!admitted) {
      reply(std::unexpected(std::move(admitted.error())));
      return;
    }
    if (admitted->later) {
      runLater([this, args, reply] { point(args, reply); }, reply);
      return;
    }
    if (!inWindow(admitted->before, args.x, args.y) || (drag && !inWindow(admitted->before, *args.to_x, *args.to_y))) {
      reply(invalid("the place is outside the window", example));
      return;
    }
    int left = 0;
    int top = 0;
    const bool shown = own != nullptr || wlr_scene_node_coords(&admitted->view->chromeParent()->node, &left, &top);
    const double lx = left + static_cast<double>(args.x) + 0.5;
    const double ly = top + static_cast<double>(args.y) + 0.5;
    if (own != nullptr) {
      // It would paste what the user selected last, wherever that was.
      if (*button == BTN_MIDDLE
          && own->sharesKeyboard(*admitted->view)
          && m_context.policy().parts.seat->wlr()->primary_selection_source != nullptr) {
        reply(refuse(
            idl::ErrorCode::Conflict, "user_active: a middle click here would paste the user's selection",
            "use another button, or the keyboard", example
        ));
        return;
      }
      if (const auto pointed = own->pointAt(*admitted->view, lx, ly); !pointed) {
        reply(refuse(idl::ErrorCode::Conflict, std::string(pointed.error()), "use the keyboard", example));
        return;
      }
      if (AgentMark* mark = admitted->view->agentMark()) {
        mark->pointAt(own->agent(), lx, ly);
      }
    } else if (shown) {
      moveTo(lx, ly);
    }
    if (own == nullptr
        && (!shown
            || View::fromSurface(m_context.policy().parts.seat->wlr()->pointer_state.focused_surface) != admitted->view)) {
      reply(refuse(
          idl::ErrorCode::Conflict, "something covers this place, or it lies outside the screen",
          "list the windows, or use the keyboard", example
      ));
      return;
    }
    if (drag) {
      hold(with->modifiers);
      this->button(*button, true);
      admitted->wait.reply = std::move(reply);
      startDrag({
          .fromX = lx,
          .fromY = ly,
          .toX = left + static_cast<double>(*args.to_x) + 0.5,
          .toY = top + static_cast<double>(*args.to_y) + 0.5,
          .tick = 0,
          .tickedMs = bootMsec(),
          .button = *button,
          .held = with->modifiers,
          .wait = std::move(admitted->wait),
      });
      return;
    }
    hold(with->modifiers);
    if (click) {
      for (uint32_t i = 0; i < count; ++i) {
        this->button(*button, true);
        this->button(*button, false);
      }
    } else if (scroll) {
      const auto wheel = [this, own](bool vertical, int64_t notches) {
        if (own != nullptr) {
          own->wheel(vertical, static_cast<int>(notches));
        } else if (notches != 0) {
          pointer().wheel(vertical, static_cast<int>(notches));
        }
      };
      wheel(true, down);
      wheel(false, right);
    }
    release(with->modifiers);
    if (own != nullptr) {
      own->rest();
    }
    await(std::move(admitted->wait), std::move(reply));
  }

  void AgentInput::type(const idl::window_type::Args& args, idl::Reply reply) {
    constexpr std::string_view example = idl::window_type::kExample;
    const size_t characters = characterCount(args.text);
    if (characters == 0 || characters > kMaxText) {
      reply(invalid("text is 1 to " + std::to_string(kMaxText) + " characters", example));
      return;
    }
    auto admitted = admit(args.id, args.rev, args.sent_ms, args.settle_ms, args.agent, true, example);
    if (!admitted) {
      reply(std::unexpected(std::move(admitted.error())));
      return;
    }
    if (admitted->later) {
      runLater([this, args, reply] { type(args, reply); }, reply);
      return;
    }
    size_t dropped = characters;
    if (AgentFocus* own = focus()) {
      dropped = own->type(args.text);
    } else if (Keyboard* keys = keyboard()) {
      dropped = m_context.policy().keys.typeText(*keys, args.text);
    }
    if (dropped > 0) {
      reply(refuse(
          idl::ErrorCode::Conflict, std::to_string(dropped) + " of the characters could not be typed",
          "look at what the window has now", example
      ));
      return;
    }
    await(std::move(admitted->wait), std::move(reply));
  }

  void AgentInput::press(const idl::window_press::Args& args, idl::Reply reply) {
    constexpr std::string_view example = idl::window_press::kExample;
    std::optional<Chord> chord = parseChord(args.keys);
    const uint32_t count = args.count.value_or(1);
    if (!chord || count < 1 || count > kMaxPresses) {
      reply(invalid("keys is a key name with modifiers before it, as ctrl+s, and count is 1 to 50", example));
      return;
    }
    if (chord->key == XKB_KEY_NoSymbol) {
      chord->key = chord->modifiers.back();
      chord->modifiers.pop_back();
    }
    auto admitted = admit(args.id, args.rev, args.sent_ms, args.settle_ms, args.agent, true, example);
    if (!admitted) {
      reply(std::unexpected(std::move(admitted.error())));
      return;
    }
    if (admitted->later) {
      runLater([this, args, reply] { press(args, reply); }, reply);
      return;
    }
    const auto noKey = [&] {
      reply(invalid("no key of the keyboard gives " + args.keys + "; type it as text", example));
    };
    if (AgentFocus* own = focus()) {
      hold(chord->modifiers);
      const bool pressed = own->press(chord->key, count);
      release(chord->modifiers);
      if (pressed) {
        await(std::move(admitted->wait), std::move(reply));
      } else {
        noKey();
      }
      return;
    }
    Keyboard* keys = keyboard();
    if (keys == nullptr || keys->wlr()->keymap == nullptr || !keyForKeysym(keys->wlr()->keymap, 0, chord->key)) {
      noKey();
      return;
    }
    hold(chord->modifiers);
    for (uint32_t i = 0; i < count; ++i) {
      m_context.policy().keys.injectKeysym(*keys, chord->key, WL_KEYBOARD_KEY_STATE_PRESSED);
      m_context.policy().keys.injectKeysym(*keys, chord->key, WL_KEYBOARD_KEY_STATE_RELEASED);
    }
    release(chord->modifiers);
    await(std::move(admitted->wait), std::move(reply));
  }

  void AgentInput::startDrag(Drag drag) {
    m_drag = std::move(drag);
    if (m_dragTimer == nullptr) {
      m_dragTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_context.policy().model.device.display()), onDragTick, this);
    }
    if (m_dragTimer == nullptr) {
      endDrag(false);
      return;
    }
    wl_event_source_timer_update(m_dragTimer, kDragTickMs);
  }

  int AgentInput::onDragTick(void* data) {
    static_cast<AgentInput*>(data)->tickDrag();
    return 0;
  }

  void AgentInput::tickDrag() {
    if (!m_drag) {
      return;
    }
    Drag& drag = *m_drag;
    const uint64_t now = bootMsec();
    if (now - drag.tickedMs > kMaxAgeMs) {
      endDrag(false);
      return;
    }
    drag.tickedMs = now;
    ++drag.tick;
    if (drag.tick <= kDragMoves) {
      if (AgentFocus* own = focus()) {
        // The user came to the window with the pointer or the keyboard.
        if (!own->pointing()) {
          endDrag(false);
          return;
        }
        const double dx = (drag.toX - drag.fromX) / kDragMoves;
        const double dy = (drag.toY - drag.fromY) / kDragMoves;
        own->pointBy(dx, dy);
        const auto view = m_context.resolveWindow({drag.wait.window}, idl::window_point::kExample);
        if (view && (*view)->agentMark() != nullptr) {
          (*view)->agentMark()->pointBy(dx, dy);
        }
      } else {
        const double part = static_cast<double>(drag.tick) / kDragMoves;
        moveTo(drag.fromX + (drag.toX - drag.fromX) * part, drag.fromY + (drag.toY - drag.fromY) * part);
      }
    } else if (drag.tick > kDragMoves + kDragRests) {
      endDrag(focus() == nullptr || focus()->pointing());
      return;
    }
    wl_event_source_timer_update(m_dragTimer, kDragTickMs);
  }

  void AgentInput::endDrag(bool drop) {
    Drag drag = std::move(*m_drag);
    m_drag.reset();
    wlr_seat* seat = m_context.policy().parts.seat->wlr();
    if (!drop && focus() == nullptr && seat->drag != nullptr) {
      wlr_seat_pointer_end_grab(seat);
    }
    button(drag.button, false);
    release(drag.held);
    idl::Reply reply = std::move(drag.wait.reply);
    if (drop) {
      await(std::move(drag.wait), std::move(reply));
      return;
    }
    reply(refuse(
        idl::ErrorCode::Cancelled, "the drag was interrupted and let go", "look at the window again",
        idl::window_point::kExample
    ));
  }

  void AgentInput::await(Wait wait, idl::Reply reply) {
    if (m_timer == nullptr) {
      m_timer = wl_event_loop_add_timer(wl_display_get_event_loop(m_context.policy().model.device.display()), onSettle, this);
    }
    wait.deadlineMs = monotonicNowMsec() + wait.settleMs;
    wait.reply = std::move(reply);
    m_waits.push_back(std::move(wait));
    settle();
  }

  void AgentInput::changed() {
    // From the timer: this is called from inside a commit.
    if (!m_waits.empty() && m_timer != nullptr) {
      wl_event_source_timer_update(m_timer, 1);
    }
  }

  int AgentInput::onSettle(void* data) {
    static_cast<AgentInput*>(data)->settle();
    return 0;
  }

  void AgentInput::settle() {
    const uint64_t now = monotonicNowMsec();
    uint64_t next = std::numeric_limits<uint64_t>::max();
    std::vector<std::pair<idl::Reply, idl::InputResult>> done;
    std::erase_if(m_waits, [&](Wait& wait) {
      const std::vector<idl::Window> windows = windowsOf(wait.app);
      const std::vector<std::string> ids = idsOf(windows);
      idl::InputResult result{.effect = "none", .rev = std::nullopt, .opened = {}, .closed = {}};
      for (const idl::Window& window : windows) {
        if (!std::ranges::contains(wait.windows, window.id.value)) {
          result.opened.push_back(window);
        }
      }
      for (const std::string& id : wait.windows) {
        if (!std::ranges::contains(ids, id)) {
          result.closed.push_back({id});
        }
      }
      const bool listChanged = !result.opened.empty() || !result.closed.empty();
      if (!listChanged) {
        wait.listChangedMs = 0;
      } else if (wait.listChangedMs == 0) {
        wait.listChangedMs = now;
      }
      bool changed = listChanged;
      bool blind = false;
      uint64_t quietMs = listChanged ? now - wait.listChangedMs : std::numeric_limits<uint64_t>::max();
      const auto view = m_context.resolveWindow({wait.window}, idl::window_point::kExample);
      if (view) {
        if (const auto seen = observeWindow(m_context.policy().model, **view, wait.rev, idl::window_point::kExample)) {
          result.rev = seen->rev;
          if (static_cast<uint64_t>(seen->rev) != wait.rev) {
            changed = true;
            quietMs = std::min<uint64_t>(quietMs, seen->quiet_ms);
          }
        } else {
          blind = true;
        }
      }
      if (!blind && now < wait.deadlineMs && m_timer != nullptr && (!changed || quietMs < kQuietMs)) {
        next = std::min(next, changed ? std::min(wait.deadlineMs, now + kQuietMs - quietMs) : wait.deadlineMs);
        return false;
      }
      if (blind || (changed && !listChanged && wait.unsure)) {
        result.effect = "unknown";
      } else if (changed) {
        result.effect = "changed";
      }
      done.emplace_back(std::move(wait.reply), std::move(result));
      return true;
    });
    if (m_timer != nullptr) {
      const uint64_t wait = next > now ? next - now : 1;
      wl_event_source_timer_update(
          m_timer,
          m_waits.empty() ? 0 : static_cast<int>(std::clamp<uint64_t>(wait, 1, std::numeric_limits<int>::max()))
      );
    }
    for (auto& [reply, result] : done) {
      reply(idl::Outcome(idl::write(result)));
    }
  }

} // namespace andromeda
