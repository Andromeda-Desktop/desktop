#include "render/scene/input_dispatcher.h"

#include "core/input/keybind_matcher.h"
#include "core/input/pointer_axis.h"
#include "core/log.h"
#include "i18n/i18n_service.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "render/scene/text_input_service.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
  constexpr Logger kLog("input");
  constexpr float kTouchScrollSlop = 8.0F;
  constexpr double kAxisLockSlop = 8.0;
  constexpr auto kAxisLockGap = std::chrono::milliseconds(100);

  bool nodeVisibleInScene(const Node* node) {
    for (const Node* current = node; current != nullptr; current = current->parent()) {
      if (!current->visible()) {
        return false;
      }
    }
    return true;
  }

  bool isTabFocusTarget(const InputArea* area) {
    return area != nullptr && area->enabled() && area->focusable() && area->tabStop() && nodeVisibleInScene(area);
  }

  void tellKeyboardFocus(const InputArea* area) {
    for (Node* node = area != nullptr ? area->parent() : nullptr; node != nullptr; node = node->parent()) {
      node->keyboardFocusEntered(*area);
    }
  }

  void collectTabFocusTargets(Node* node, std::vector<InputArea*>& out) {
    if (node == nullptr || !node->visible() || node->excludeSubtreeFromTabOrder()) {
      return;
    }
    if (auto* area = dynamic_cast<InputArea*>(node); isTabFocusTarget(area)) {
      out.push_back(area);
    }
    for (const auto& child : node->children()) {
      collectTabFocusTargets(child.get(), out);
    }
  }

  bool nodeAttachedToRoot(const Node* node, const Node* root) {
    if (node == nullptr || root == nullptr) {
      return false;
    }
    for (const auto* current = node; current != nullptr; current = current->parent()) {
      if (current == root) {
        return true;
      }
    }
    return false;
  }

  InputArea* inputAreaAcceptingButton(InputArea* area, std::uint32_t button) {
    for (Node* node = area; node != nullptr; node = node->parent()) {
      auto* candidate = dynamic_cast<InputArea*>(node);
      if (candidate != nullptr && candidate->enabled() && candidate->acceptsButton(button)) {
        return candidate;
      }
    }
    return nullptr;
  }

  // The trail of what the user pressed (protocols/action_trail.h). A label is logged only when it is one of our own
  // texts: others name files, windows, people and messages.
  void logUse(const InputArea& area, const char* verb) {
    const Accessible* control = nullptr;
    for (const Node* node = &area; node != nullptr; node = node->parent()) {
      const Accessible* accessible = node->accessible();
      if (accessible != nullptr && accessibleRoleNeedsName(accessible->role)) {
        control = accessible;
        break;
      }
    }
    if (control == nullptr || control->role == AccessibleRole::Window || control->role == AccessibleRole::Dialog) {
      return;
    }
    const std::string_view label = i18n::Service::instance().englishOf(control->name);
    if (label.empty()) {
      kLog.debug("{} a {}", verb, accessibleRoleName(control->role));
    } else {
      kLog.debug("{} the {} \"{}\"", verb, accessibleRoleName(control->role), label);
    }
  }

} // namespace

namespace {
  std::vector<InputDispatcher*>& liveDispatchers() {
    static std::vector<InputDispatcher*> dispatchers;
    return dispatchers;
  }
} // namespace

InputDispatcher::~InputDispatcher() {
  m_lifetime.reset();
  std::erase(liveDispatchers(), this);
}

InputDispatcher* InputDispatcher::owning(const Node* node) {
  for (; node != nullptr; node = node->parent()) {
    for (InputDispatcher* dispatcher : liveDispatchers()) {
      if (dispatcher->m_sceneRoot == node) {
        return dispatcher;
      }
    }
  }
  return nullptr;
}

void InputDispatcher::setSceneRoot(Node* root) {
  std::erase(liveDispatchers(), this);
  if (root != nullptr) {
    liveDispatchers().push_back(this);
  }
  if (root != m_sceneRoot) {
    if (root != nullptr) {
      endFingerScrolls();
    }
    m_fingerScroll = {};
    cancelPointerCapture();
    forgetHover(m_hoveredArea);
  }
  if (root == nullptr && m_focusedArea != nullptr) {
    clearTextInputFocus(m_focusedArea);
    s_sceneTeardown = true;
    m_focusedArea->dispatchFocusLoss();
    s_sceneTeardown = false;
    m_focusedArea = nullptr;
  }

  m_sceneRoot = root;
  if (m_sceneRoot != nullptr && m_hasPointerPosition) {
    updateHover(m_lastPointerX, m_lastPointerY, m_lastSerial);
  }
}

void InputDispatcher::setHoverChangeCallback(HoverChangeCallback callback) {
  m_hoverChangeCallback = std::move(callback);
}

void InputDispatcher::setFocusChangeCallback(FocusChangeCallback callback) {
  m_focusChangeCallback = std::move(callback);
}

void InputDispatcher::setFocusRevealCallback(FocusRevealCallback callback) {
  m_focusRevealCallback = std::move(callback);
}

void InputDispatcher::setPressCallback(PressCallback callback) { m_pressCallback = std::move(callback); }

void InputDispatcher::setCursorShapeCallback(CursorShapeCallback callback) {
  m_cursorShapeCallback = std::move(callback);
}

void InputDispatcher::setTextInputContext(
    Surface* surface, TextInputService* service, bool keyboardFocusActivation, Surface* keyboardFocusParentSurface
) {
  if ((m_textInputSurface != surface || m_textInputService != service) && m_focusedArea != nullptr) {
    clearTextInputFocus(m_focusedArea);
  }
  m_textInputSurface = surface;
  m_textInputService = service;
  m_textInputKeyboardFocusActivation = keyboardFocusActivation;
  m_textInputKeyboardFocusParentSurface = keyboardFocusParentSurface;
  syncTextInputFocus();
}

void InputDispatcher::pointerEnter(float x, float y, std::uint32_t serial) {
  m_lastSerial = serial;
  m_lastPointerX = x;
  m_lastPointerY = y;
  m_hasPointerPosition = true;
  m_surfaceMoved = false;
  updateHover(x, y, serial);
}

void InputDispatcher::pointerLeave() {
  // The end of a finger scroll goes to the surface under the pointer, which is no longer this one.
  endFingerScrolls();
  m_touchGesture = {};
  cancelPointerCapture();
  m_hasPointerPosition = false;
  if (m_hoveredArea != nullptr) {
    auto* old = m_hoveredArea;
    old->dispatchLeave();
    m_hoveredArea = nullptr;
    hoverChanged(old, nullptr);
  }
  // Restore the default cursor while the enter serial is still valid.
  // Some compositors such as Hyprland keep the last wp_cursor_shape until the client clears it.
  updateCursor(m_lastSerial);
}

void InputDispatcher::pointerMotion(float x, float y, std::uint32_t serial) {
  if (serial != 0) {
    m_lastSerial = serial;
  }
  // Rulebook 11: pointer use hides the key focus ring; a repeat of the same position is not use.
  const bool moved = !std::exchange(m_surfaceMoved, false) && m_hasPointerPosition
      && (x != m_lastPointerX || y != m_lastPointerY);
  if (moved && std::exchange(s_focusVisible, false) && m_focusedArea != nullptr) {
    m_focusedArea->dispatchFocusVisibleChange();
  }
  m_lastPointerX = x;
  m_lastPointerY = y;
  m_hasPointerPosition = true;

  if (m_touchGesture.pending) {
    const float dx = x - m_touchGesture.pressX;
    const float dy = y - m_touchGesture.pressY;
    if (std::max(std::abs(dx), std::abs(dy)) < kTouchScrollSlop) {
      return;
    }

    pruneDetachedAreas();
    InputArea* area = std::abs(dy) >= std::abs(dx) ? m_touchGesture.verticalArea : m_touchGesture.horizontalArea;
    auto gesture = std::exchange(m_touchGesture, {});
    if (area != nullptr) {
      m_capturedArea = area;
      trackArea(area);
      float localX = 0.0F;
      float localY = 0.0F;
      (void)Node::mapFromScene(area, gesture.pressX, gesture.pressY, localX, localY);
      if (m_pressChangeCallback) {
        m_pressChangeCallback(*area, gesture.button, true);
      }
      area->dispatchPress(
          localX, localY, gesture.button, true, gesture.pressX, gesture.pressY, gesture.serial, gesture.time
      );
    } else {
      (void)pointerButton(gesture.pressX, gesture.pressY, gesture.button, true, gesture.serial, gesture.time, false);
    }
  }

  updateHover(x, y, m_lastSerial);
}

bool InputDispatcher::pointerButton(
    float x, float y, std::uint32_t button, bool pressed, std::uint32_t serial, std::uint32_t time, bool touch
) {
  if (pressed && std::exchange(s_focusVisible, false) && m_focusedArea != nullptr) {
    m_focusedArea->dispatchFocusVisibleChange();
  }
  if (m_touchGesture.pending && pressed) {
    m_touchGesture = {};
  } else if (m_touchGesture.pending && button == m_touchGesture.button) {
    auto gesture = std::exchange(m_touchGesture, {});
    (void)pointerButton(gesture.pressX, gesture.pressY, gesture.button, true, gesture.serial, gesture.time, false);
  }
  if (serial != 0) {
    m_lastSerial = serial;
  }
  m_lastPointerX = x;
  m_lastPointerY = y;
  m_hasPointerPosition = true;

  pruneDetachedAreas();
  if (pressed && m_pressCallback) {
    m_pressCallback(x, y);
  }

  InputArea* target = m_capturedArea;
  if (target == nullptr) {
    if (pressed) {
      target = inputAreaAcceptingButton(findInputAreaAt(x, y), button);
    }
    if (target == nullptr) {
      target = inputAreaAcceptingButton(m_hoveredArea, button);
    }
  }

  // Press with no target: subtree may have been rebuilt (same global coords, new InputArea*).
  if (target == nullptr && m_capturedArea == nullptr && pressed && m_hasPointerPosition) {
    updateHover(x, y, m_lastSerial);
    target = inputAreaAcceptingButton(findInputAreaAt(x, y), button);
    if (target == nullptr) {
      target = inputAreaAcceptingButton(m_hoveredArea, button);
    }
  }

  if (touch && pressed && target != nullptr) {
    InputArea* verticalArea = nullptr;
    InputArea* horizontalArea = nullptr;
    for (Node* node = target->parent(); node != nullptr; node = node->parent()) {
      auto* area = dynamic_cast<InputArea*>(node);
      if (area == nullptr || !area->enabled()) {
        continue;
      }
      if (verticalArea == nullptr && area->touchScrollAxis() == InputArea::TouchScrollAxis::Vertical) {
        verticalArea = area;
      } else if (horizontalArea == nullptr && area->touchScrollAxis() == InputArea::TouchScrollAxis::Horizontal) {
        horizontalArea = area;
      }
      if (verticalArea != nullptr && horizontalArea != nullptr) {
        break;
      }
    }
    if (verticalArea != nullptr || horizontalArea != nullptr) {
      m_touchGesture = TouchScrollGesture{
          .pending = true,
          .pressX = x,
          .pressY = y,
          .button = button,
          .serial = serial,
          .time = time,
          .verticalArea = verticalArea,
          .horizontalArea = horizontalArea,
      };
      if (verticalArea != nullptr) {
        trackArea(verticalArea);
      }
      if (horizontalArea != nullptr) {
        trackArea(horizontalArea);
      }
      return true;
    }
  }

  if (target != nullptr) {
    if (pressed && m_capturedArea == nullptr) {
      if (target != m_focusedArea && m_focusedArea != nullptr && target->focusable()) {
        setFocus(nullptr);
        pruneDetachedAreas();
        updateHover(x, y, m_lastSerial);
        target = inputAreaAcceptingButton(findInputAreaAt(x, y), button);
        if (target == nullptr) {
          target = inputAreaAcceptingButton(m_hoveredArea, button);
        }
        if (target == nullptr) {
          return false;
        }
      }
      if (target->focusable()) {
        changeFocus(target, FocusPlacement::KeepViewport);
      }
    }

    float localX = 0.0F;
    float localY = 0.0F;
    (void)Node::mapFromScene(target, x, y, localX, localY);
    // Register capture before dispatchPress.
    if (pressed) {
      m_capturedArea = target;
      trackArea(target);
    }
    if (m_pressChangeCallback) {
      m_pressChangeCallback(*target, button, pressed);
    }
    if (pressed) {
      logUse(*target, "pressed");
    }
    target->dispatchPress(localX, localY, button, pressed, x, y, serial, time);
    if (pressed) {
      if (m_capturedArea == nullptr) {
        updateHover(x, y, m_lastSerial);
      }
    } else {
      m_capturedArea = nullptr;
      updateHover(x, y, m_lastSerial);
      // Pointer clicks on switches and buttons should not leave keyboard focus behind.
      // Settings rebuilds restore stashed focus and can land on the wrong control.
      if (m_focusedArea == target && target->textInputClient() == nullptr && !target->retainsFocusOnPointerRelease()) {
        setFocus(nullptr);
      }
    }
    return true;
  }

  // Release lost its capture (e.g. onClick rebuilt the scene); restore hover without mis-delivering the release.
  if (!pressed && m_capturedArea == nullptr && m_hasPointerPosition) {
    updateHover(x, y, m_lastSerial);
  }

  if (pressed) {
    setFocus(nullptr);
  }
  return false;
}

void InputDispatcher::forgetHover(InputArea* area) {
  if (area == nullptr || area != m_hoveredArea) {
    return;
  }
  m_hoveredArea = nullptr;
  area->dispatchLeave();
  s_hoverForgotten = true;
  hoverChanged(area, nullptr);
  s_hoverForgotten = false;
  updateCursor(m_lastSerial);
}

void InputDispatcher::syncPointerHover() {
  if (!m_hasPointerPosition || m_capturedArea != nullptr) {
    return;
  }
  struct ScrollHoverScope {
    bool prev = std::exchange(s_scrollHover, true);
    ~ScrollHoverScope() { s_scrollHover = prev; }
  } scope;
  updateHover(m_lastPointerX, m_lastPointerY, m_lastSerial);
}

bool InputDispatcher::passAxisLock(InputArea* target, std::uint32_t axis, std::uint32_t axisSource, double& value) {
  bool locks = false;
  for (Node* node = target; node != nullptr && !locks; node = node->parent()) {
    const auto* area = dynamic_cast<const InputArea*>(node);
    locks = area != nullptr && area->locksScrollAxis();
  }
  if (axisSource != AxisSource::Finger || !locks || axis > PointerAxis::Horizontal) {
    return true;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - m_axisLockLast > kAxisLockGap) {
    m_axisLock = AxisLock::Idle;
  }
  m_axisLockLast = now;
  if (m_axisLock == AxisLock::Idle) {
    m_axisLock = AxisLock::Deciding;
    m_axisLockHeld = {};
  }
  if (m_axisLock == AxisLock::Deciding) {
    m_axisLockHeld[axis] += value;
    if (std::abs(m_axisLockHeld[axis]) < kAxisLockSlop) {
      return false;
    }
    m_axisLock = axis == PointerAxis::Vertical ? AxisLock::Vertical : AxisLock::Horizontal;
    value = m_axisLockHeld[axis];
    return true;
  }
  return m_axisLock == (axis == PointerAxis::Vertical ? AxisLock::Vertical : AxisLock::Horizontal);
}

bool InputDispatcher::pointerAxisStop(std::uint32_t axis) {
  pruneDetachedAreas();
  if (m_axisLock == AxisLock::Deciding
      || m_axisLock == (axis == PointerAxis::Vertical ? AxisLock::Vertical : AxisLock::Horizontal)) {
    m_axisLock = AxisLock::Idle;
  }
  const FingerScroll scroll =
      axis < m_fingerScroll.size() ? std::exchange(m_fingerScroll[axis], {}) : FingerScroll{};
  Node* start = scroll.area != nullptr ? scroll.area : m_capturedArea != nullptr ? m_capturedArea : m_hoveredArea;
  for (Node* node = start; node != nullptr; node = node->parent()) {
    auto* area = dynamic_cast<InputArea*>(node);
    if (area != nullptr && area->enabled() && area->dispatchAxisStop(axis)) {
      return true;
    }
  }
  return false;
}

void InputDispatcher::axisStopped(std::uint32_t axis) {
  // A handler may close a window and its dispatcher.
  const std::vector<InputDispatcher*> dispatchers = liveDispatchers();
  for (InputDispatcher* dispatcher : dispatchers) {
    if (std::ranges::contains(liveDispatchers(), dispatcher) && axis < dispatcher->m_fingerScroll.size()
        && dispatcher->m_fingerScroll[axis].active) {
      (void)dispatcher->pointerAxisStop(axis);
    }
  }
}

void InputDispatcher::endFingerScrolls() {
  for (std::uint32_t axis = 0; axis < m_fingerScroll.size(); ++axis) {
    if (m_fingerScroll[axis].active) {
      (void)pointerAxisStop(axis);
    }
  }
}

bool InputDispatcher::pointerAxis(
    float x, float y, std::uint32_t axis, std::uint32_t axisSource, double value, std::int32_t discrete,
    std::int32_t value120, float lines, std::uint32_t axisGestureSerial
) {
  pruneDetachedAreas();
  InputArea* target = m_capturedArea != nullptr ? m_capturedArea : findInputAreaAt(x, y);
  if (target == nullptr) {
    return false;
  }
  const bool finger = axisSource == AxisSource::Finger && axis < m_fingerScroll.size();
  if (finger) {
    m_fingerScroll[axis].active = true;
  }
  if (!passAxisLock(target, axis, axisSource, value)) {
    return true;
  }

  bool consumedAny = false;
  for (Node* node = target; node != nullptr; node = node->parent()) {
    auto* area = dynamic_cast<InputArea*>(node);
    if (area == nullptr || !area->enabled()) {
      continue;
    }

    float localX = 0.0F;
    float localY = 0.0F;
    (void)Node::mapFromScene(area, x, y, localX, localY);
    const bool consumed =
        area->dispatchAxis(localX, localY, axis, axisSource, value, discrete, value120, lines, axisGestureSerial);

    if (!consumed) {
      continue;
    }

    if (finger && !consumedAny && m_fingerScroll[axis].area != area) {
      m_fingerScroll[axis].area = area;
      trackArea(area);
    }
    consumedAny = true;
    if (!area->propagateEvents()) {
      break;
    }
  }
  return consumedAny;
}

void InputDispatcher::pointerPinch(float x, float y, const InputArea::PinchData& data) {
  pruneDetachedAreas();
  for (Node* node = findInputAreaAt(x, y); node != nullptr; node = node->parent()) {
    auto* area = dynamic_cast<InputArea*>(node);
    if (area == nullptr || !area->enabled() || !area->handlesPinch()) {
      continue;
    }
    InputArea::PinchData local = data;
    (void)Node::mapFromScene(area, x, y, local.localX, local.localY);
    area->dispatchPinch(local);
    return;
  }
}

void InputDispatcher::cancelPointerCapture() {
  m_touchGesture = {};
  if (m_capturedArea == nullptr || m_cancelingPointerCapture) {
    return;
  }
  m_cancelingPointerCapture = true;
  if (m_pressChangeCallback) {
    m_pressChangeCallback(*m_capturedArea, 0, false);
  }
  m_capturedArea->dispatchCancel();
  m_capturedArea = nullptr;
  m_cancelingPointerCapture = false;
  updateCursor(m_lastSerial);
}

InputArea* InputDispatcher::firstTabFocusUnder(Node* subtree) const {
  if (subtree == nullptr) {
    return nullptr;
  }
  std::vector<InputArea*> order;
  order.reserve(32);
  collectTabFocusTargets(subtree, order);
  return order.empty() ? nullptr : order.front();
}

InputArea* InputDispatcher::lastTabFocusUnder(Node* subtree) const {
  if (subtree == nullptr) {
    return nullptr;
  }
  std::vector<InputArea*> order;
  order.reserve(32);
  collectTabFocusTargets(subtree, order);
  return order.empty() ? nullptr : order.back();
}

bool InputDispatcher::cycleTabFocusInSubtree(Node* subtree, bool reverse) {
  if (subtree == nullptr) {
    return false;
  }
  std::vector<InputArea*> order;
  order.reserve(32);
  collectTabFocusTargets(subtree, order);
  if (order.empty()) {
    return false;
  }
  s_focusVisible = true;

  auto it = std::ranges::find(order, m_focusedArea);
  InputArea* next = nullptr;
  if (it == order.end()) {
    next = reverse ? order.back() : order.front();
  } else if (reverse) {
    next = it == order.begin() ? order.back() : *std::prev(it);
  } else {
    next = std::next(it) == order.end() ? order.front() : *std::next(it);
  }
  setFocus(next);
  tellKeyboardFocus(m_focusedArea);
  return true;
}

void InputDispatcher::keyEvent(
    std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers, bool pressed, bool preedit
) {
  pruneDetachedAreas();
  if (pressed && !preedit && (m_focusedArea == nullptr || !m_focusedArea->capturesTab())) {
    if (KeybindMatcher::matches(KeybindAction::TabPrevious, sym, modifiers) && cycleTabFocus(true)) {
      return;
    }

    if (KeybindMatcher::matches(KeybindAction::TabNext, sym, modifiers) && cycleTabFocus(false)) {
      return;
    }
  }
  if (m_focusedArea != nullptr) {
    if (pressed && !preedit && KeybindMatcher::matches(KeybindAction::Validate, sym, modifiers)) {
      logUse(*m_focusedArea, "confirmed");
    }
    m_focusedArea->dispatchKey(sym, utf32, modifiers, pressed, preedit);
  }
}

bool InputDispatcher::cycleTabFocus(bool reverse) {
  if (m_sceneRoot == nullptr) {
    return false;
  }

  std::vector<InputArea*> order;
  order.reserve(32);
  collectTabFocusTargets(m_sceneRoot, order);
  if (order.empty()) {
    return false;
  }
  s_focusVisible = true;

  auto it = std::ranges::find(order, m_focusedArea);
  InputArea* next = nullptr;
  if (it == order.end()) {
    next = reverse ? order.back() : order.front();
  } else if (reverse) {
    next = it == order.begin() ? order.back() : *std::prev(it);
  } else {
    next = std::next(it) == order.end() ? order.front() : *std::next(it);
  }
  setFocus(next);
  tellKeyboardFocus(m_focusedArea);
  return true;
}

void InputDispatcher::stashTabFocus() {
  TabFocusSnapshot snapshot = captureTabFocus();
  m_stashedTabFocusIndex = snapshot.index;
  m_stashedTabFocusKey = std::move(snapshot.key);
}

InputDispatcher::TabFocusSnapshot InputDispatcher::captureTabFocus() const {
  TabFocusSnapshot snapshot;
  if (m_sceneRoot == nullptr || m_focusedArea == nullptr) {
    return snapshot;
  }

  if (!m_focusedArea->tabFocusKey().empty()) {
    snapshot.key = std::string(m_focusedArea->tabFocusKey());
    if (const TextInputClient* client = m_focusedArea->textInputClient(); client != nullptr) {
      snapshot.selection = client->textSelection();
    }
    return snapshot;
  }

  std::vector<InputArea*> order;
  order.reserve(32);
  collectTabFocusTargets(m_sceneRoot, order);
  if (order.empty()) {
    return snapshot;
  }

  const auto it = std::ranges::find(order, m_focusedArea);
  if (it == order.end()) {
    return snapshot;
  }
  snapshot.index = static_cast<std::size_t>(std::distance(order.begin(), it));
  return snapshot;
}

void InputDispatcher::restoreStashedTabFocus() {
  TabFocusSnapshot snapshot{
      .index = m_stashedTabFocusIndex,
      .key = std::move(m_stashedTabFocusKey),
  };
  m_stashedTabFocusIndex.reset();
  m_stashedTabFocusKey.reset();
  restoreTabFocus(std::move(snapshot));
}

void InputDispatcher::restoreTabFocus(TabFocusSnapshot snapshot) {
  if (m_sceneRoot == nullptr) {
    return;
  }

  std::vector<InputArea*> order;
  order.reserve(32);
  collectTabFocusTargets(m_sceneRoot, order);
  if (order.empty()) {
    return;
  }

  if (snapshot.key.has_value()) {
    const auto it = std::ranges::find_if(order, [key = *snapshot.key](const InputArea* area) {
      return area != nullptr && area->tabFocusKey() == key;
    });
    if (it != order.end()) {
      setFocus(*it);
      if (TextInputClient* client = (*it)->textInputClient(); client != nullptr && snapshot.selection) {
        client->selectText(*snapshot.selection);
      }
    }
    return;
  }

  if (!snapshot.index.has_value()) {
    return;
  }

  const std::size_t index = std::min(*snapshot.index, order.size() - 1);
  setFocus(order[index]);
}

void InputDispatcher::setFocus(InputArea* area) { changeFocus(area, FocusPlacement::Reveal); }

void InputDispatcher::changeFocus(InputArea* area, FocusPlacement placement) {
  if (area == m_focusedArea) {
    // A text field can retain its pointer focus while clipped. A later Tab or AT request on this
    // very target must still reveal it, without sending a duplicate focus gain/change.
    if (placement == FocusPlacement::Reveal && area != nullptr && m_focusRevealCallback) {
      m_focusRevealCallback(*area);
    }
    return;
  }
  InputArea* const old = m_focusedArea;
  if (m_focusedArea != nullptr) {
    clearTextInputFocus(m_focusedArea);
    m_focusedArea->dispatchFocusLoss();
  }
  m_focusedArea = area;
  if (m_focusedArea != nullptr) {
    trackArea(m_focusedArea);
    m_focusedArea->dispatchFocusGain();
    if (m_focusedArea != nullptr) {
      m_focusedArea->dispatchWindowActive(m_windowActive);
    }
    syncTextInputFocus();
  }
  if (m_focusChangeCallback) {
    m_focusChangeCallback(old, m_focusedArea);
  }
  // A general focus observer may have moved focus or rebuilt the scene.
  if (placement == FocusPlacement::Reveal && area != nullptr && area == m_focusedArea && m_focusRevealCallback) {
    m_focusRevealCallback(*area);
  }
}

void InputDispatcher::setWindowActive(bool active) {
  if (active == m_windowActive) {
    return;
  }
  m_windowActive = active;
  if (m_focusedArea != nullptr) {
    m_focusedArea->dispatchWindowActive(active);
  }
}

InputArea* InputDispatcher::inputAreaAt(float x, float y) { return findInputAreaAt(x, y); }

InputArea* InputDispatcher::findInputAreaAt(float x, float y) {
  if (m_sceneRoot == nullptr) {
    return nullptr;
  }

  auto* hitNode = Node::hitTest(m_sceneRoot, x, y);
  if (hitNode == nullptr) {
    return nullptr;
  }

  for (auto* node = hitNode; node != nullptr; node = node->parent()) {
    auto* area = dynamic_cast<InputArea*>(node);
    if (area != nullptr && area->enabled()) {
      return area;
    }
  }

  return nullptr;
}

void InputDispatcher::updateHover(float x, float y, std::uint32_t serial) {
  pruneDetachedAreas();

  // While a button is held, all motion goes to the captured area; hover stays frozen.
  if (m_capturedArea != nullptr) {
    float localX = 0.0F;
    float localY = 0.0F;
    (void)Node::mapFromScene(m_capturedArea, x, y, localX, localY);
    m_capturedArea->dispatchMotion(localX, localY);
    updateCursor(serial);
    return;
  }

  auto* area = findInputAreaAt(x, y);

  if (area != m_hoveredArea) {
    auto* old = m_hoveredArea;
    if (old != nullptr) {
      old->dispatchLeave();
    }
    m_hoveredArea = area;
    hoverChanged(old, m_hoveredArea);
    if (m_hoveredArea != nullptr) {
      trackArea(m_hoveredArea);
      float localX = 0.0F;
      float localY = 0.0F;
      (void)Node::mapFromScene(m_hoveredArea, x, y, localX, localY);
      m_hoveredArea->dispatchEnter(localX, localY);
    }
  } else if (m_hoveredArea != nullptr) {
    float localX = 0.0F;
    float localY = 0.0F;
    (void)Node::mapFromScene(m_hoveredArea, x, y, localX, localY);
    m_hoveredArea->dispatchMotion(localX, localY);
  }

  updateCursor(serial);
}

void InputDispatcher::hoverChanged(InputArea* old, InputArea* next) {
  // Only the new area's ancestors are walked: the old area may be inside a subtree that is being freed.
  std::vector<std::pair<HoverTracker*, std::weak_ptr<bool>>> trackers;
  for (Node* node = next; node != nullptr; node = node->parent()) {
    if (auto* tracker = dynamic_cast<HoverTracker*>(node)) {
      trackers.emplace_back(tracker, tracker->hoverToken());
    }
  }
  auto left = std::exchange(m_hoverTrackers, trackers);
  for (const auto& [tracker, token] : left) {
    const bool stays = std::ranges::any_of(trackers, [tracker](const auto& entry) { return entry.first == tracker; });
    if (!stays && !token.expired()) {
      tracker->hoverMoved(nullptr);
    }
  }
  for (const auto& [tracker, token] : trackers) {
    if (!token.expired()) {
      tracker->hoverMoved(next);
    }
  }
  if (m_hoverChangeCallback) {
    m_hoverChangeCallback(old, next);
  }
}

bool InputDispatcher::isAttachedToScene(const InputArea* area) const { return nodeAttachedToRoot(area, m_sceneRoot); }

void InputDispatcher::pruneDetachedAreas() {
  if (m_capturedArea != nullptr && !isAttachedToScene(m_capturedArea)) {
    cancelPointerCapture();
  }
  if (m_touchGesture.verticalArea != nullptr && !isAttachedToScene(m_touchGesture.verticalArea)) {
    m_touchGesture.verticalArea = nullptr;
  }
  if (m_touchGesture.horizontalArea != nullptr && !isAttachedToScene(m_touchGesture.horizontalArea)) {
    m_touchGesture.horizontalArea = nullptr;
  }
  for (FingerScroll& scroll : m_fingerScroll) {
    if (scroll.area != nullptr && !isAttachedToScene(scroll.area)) {
      scroll.area = nullptr;
    }
  }
  if (!isAttachedToScene(m_hoveredArea) && m_hoveredArea != nullptr) {
    auto* old = m_hoveredArea;
    old->dispatchLeave();
    m_hoveredArea = nullptr;
    hoverChanged(old, nullptr);
    updateCursor(m_lastSerial);
  }

  if (!isAttachedToScene(m_focusedArea)) {
    if (m_focusedArea != nullptr) {
      clearTextInputFocus(m_focusedArea);
      m_focusedArea->dispatchFocusLoss();
    }
    m_focusedArea = nullptr;
  }
}

void InputDispatcher::trackArea(InputArea* area) {
  area->observeDestruction(m_lifetime, [this](InputArea* a) {
    const bool ownedCursor = m_hoveredArea == a || m_capturedArea == a;
    if (m_capturedArea == a) {
      m_capturedArea = nullptr;
    }
    if (m_touchGesture.verticalArea == a) {
      m_touchGesture.verticalArea = nullptr;
    }
    if (m_touchGesture.horizontalArea == a) {
      m_touchGesture.horizontalArea = nullptr;
    }
    for (FingerScroll& scroll : m_fingerScroll) {
      if (scroll.area == a) {
        scroll.area = nullptr;
      }
    }
    if (m_hoveredArea == a) {
      m_hoveredArea = nullptr;
      hoverChanged(a, nullptr);
    }
    if (m_focusedArea == a) {
      clearTextInputFocus(a);
      m_focusedArea = nullptr;
    }
    if (ownedCursor) {
      updateCursor(m_lastSerial);
    }
  });
}

void InputDispatcher::clearTextInputFocus(InputArea* area) {
  if (m_textInputService == nullptr || area == nullptr) {
    return;
  }
  if (auto* client = area->textInputClient(); client != nullptr) {
    m_textInputService->clearFocusedClient(client);
  }
}

void InputDispatcher::setTextInputClient(InputArea& area, TextInputClient* client) {
  if (area.textInputClient() == client) {
    return;
  }
  const bool focused = m_focusedArea == &area;
  if (focused) {
    clearTextInputFocus(&area);
  }
  area.setTextInputClient(client);
  if (focused) {
    syncTextInputFocus();
  }
}

void InputDispatcher::syncTextInputFocus() {
  if (m_textInputService == nullptr || m_textInputSurface == nullptr || m_focusedArea == nullptr) {
    return;
  }
  if (auto* client = m_focusedArea->textInputClient(); client != nullptr) {
    m_textInputService->setFocusedClient(
        m_textInputSurface, client, m_textInputKeyboardFocusActivation, m_textInputKeyboardFocusParentSurface
    );
  }
}

void InputDispatcher::updateCursor(std::uint32_t serial) {
  if (!m_cursorShapeCallback) {
    return;
  }

  InputArea* cursorAuthority = m_capturedArea != nullptr ? m_capturedArea : m_hoveredArea;
  const CursorShape shape =
      cursorAuthority != nullptr ? cursorAuthority->cursorShape().value_or(CursorShape::Default) : CursorShape::Default;

  m_cursorShapeCallback(serial, shape);
}
