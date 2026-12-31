#include "assist/text_input.h"

#include "assist/keyboard_lift.h"
#include "assist/magnifier.h"
#include "core/render_device.h"
#include "model/layer_host.h"
#include "output/output.h"
#include "output/screens.h"
#include "policy/desktop_shell_part.h"
#include "policy/input_capture_part.h"
#include "policy/large_text_part.h"
#include "policy/policy_context.h"
#include "policy/seat_part.h"
#include "scene/scene_layers.h"
#include "seat/keyboards.h"
#include "view/popup.h"
#include "wlr.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <wayland-protocols/text-input-unstable-v3-enum.h>

namespace andromeda {

  namespace {
    uintptr_t fieldId(const wlr_text_input_v3* input) { return reinterpret_cast<uintptr_t>(input); }

    void removeListener(wl_listener& listener) {
      if (listener.link.next == nullptr) {
        return;
      }
      wl_list_remove(&listener.link);
      listener.link.next = nullptr;
      listener.link.prev = nullptr;
    }

    std::uint64_t nowMs() {
      return static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
              .count()
      );
    }
  } // namespace

  InputMethodRelay::TextInput::~TextInput() {
    removeListener(enable);
    removeListener(commit);
    removeListener(disable);
    removeListener(destroy);
  }

  InputMethodRelay::Popup::~Popup() {
    removeListener(destroy);
    removeListener(surfaceCommit);
    if (tree != nullptr) {
      wlr_scene_node_destroy(&tree->node);
      tree = nullptr;
    }
  }

  InputMethodRelay::InputMethodRelay(const PolicyContext& context) : m_context(context) {
    m_textInputManager = wlr_text_input_manager_v3_create(context.model.device.display());
    m_inputMethodManager = wlr_input_method_manager_v2_create(context.model.device.display());

    m_newTextInput.notify = onNewTextInput;
    wl_signal_add(&m_textInputManager->events.new_text_input, &m_newTextInput);
    m_newInputMethod.notify = onNewInputMethod;
    wl_signal_add(&m_inputMethodManager->events.new_input_method, &m_newInputMethod);
    m_keyboardFocusChange.notify = onKeyboardFocusChange;
    wl_signal_add(&context.above.seat->wlr()->keyboard_state.events.focus_change, &m_keyboardFocusChange);
  }

  InputMethodRelay::~InputMethodRelay() {
    removeListener(m_grabDestroy);
    removeListener(m_inputMethodCommit);
    removeListener(m_inputMethodGrabKeyboard);
    removeListener(m_inputMethodDestroy);
    removeListener(m_inputMethodNewPopup);
    removeListener(m_keyboardFocusChange);
    removeListener(m_newInputMethod);
    removeListener(m_newTextInput);
    m_popups.clear();
    m_textInputs.clear();
  }

  wlr_input_method_keyboard_grab_v2* InputMethodRelay::grabForKeyboard(wlr_keyboard* keyboard) const {
    if (m_inputMethod == nullptr
        || m_inputMethod->keyboard_grab == nullptr
        || keyboard == nullptr
        || ownsKeyboard(keyboard)) {
      return nullptr;
    }
    return m_inputMethod->keyboard_grab;
  }

  bool InputMethodRelay::ownsKeyboard(wlr_keyboard* keyboard) const {
    if (m_inputMethod == nullptr || keyboard == nullptr) {
      return false;
    }
    wlr_virtual_keyboard_v1* virtualKeyboard = wlr_input_device_get_virtual_keyboard(&keyboard->base);
    return virtualKeyboard != nullptr
        && wl_resource_get_client(virtualKeyboard->resource) == wl_resource_get_client(m_inputMethod->resource);
  }

  void InputMethodRelay::canonicalizeOwnedKeyboardKeymap(wlr_keyboard* keyboard) const {
    if (!ownsKeyboard(keyboard) || m_inputMethod->keyboard_grab == nullptr) {
      return;
    }
    wlr_keyboard* grabbedKeyboard = m_inputMethod->keyboard_grab->keyboard;
    if (grabbedKeyboard == nullptr
        || grabbedKeyboard->keymap == nullptr
        || keyboard->keymap == nullptr
        || grabbedKeyboard->keymap == keyboard->keymap
        || !wlr_keyboard_keymaps_match(grabbedKeyboard->keymap, keyboard->keymap)) {
      return;
    }
    // An input method can send the grabbed map back through its virtual
    // keyboard. Share the map object so selecting that mirror is not exposed
    // to every client as a keymap change.
    wlr_keyboard_set_keymap(keyboard, grabbedKeyboard->keymap);
  }

  void InputMethodRelay::onNewTextInput(wl_listener* listener, void* data) {
    InputMethodRelay* self;
    self = wl_container_of(listener, self, m_newTextInput);
    self->handleNewTextInput(static_cast<wlr_text_input_v3*>(data));
  }

  void InputMethodRelay::onTextInputEnable(wl_listener* listener, void* /*data*/) {
    TextInput* textInput;
    textInput = wl_container_of(listener, textInput, enable);
    textInput->relay->updateActiveTextInput();
    textInput->relay->reportCaret(*textInput->input);
    wlr_text_input_v3_send_done(textInput->input);
    textInput->relay->refreshDictation();
  }

  void InputMethodRelay::onTextInputCommit(wl_listener* listener, void* /*data*/) {
    TextInput* textInput;
    textInput = wl_container_of(listener, textInput, commit);
    if (textInput->relay->m_activeTextInput == textInput->input) {
      textInput->relay->sendStateToInputMethod();
      textInput->relay->updatePopupPositions();
      textInput->relay->reportTextInputState();
      textInput->relay->textInputChanged();
    }
    textInput->relay->reportCaret(*textInput->input);
    textInput->relay->refreshDictation();
  }

  void InputMethodRelay::onTextInputDisable(wl_listener* listener, void* /*data*/) {
    TextInput* textInput;
    textInput = wl_container_of(listener, textInput, disable);
    textInput->relay->updateActiveTextInput();
    textInput->relay->reportCaret(*textInput->input);
    textInput->relay->refreshDictation();
  }

  void InputMethodRelay::onTextInputDestroy(wl_listener* listener, void* /*data*/) {
    TextInput* textInput;
    textInput = wl_container_of(listener, textInput, destroy);
    textInput->relay->handleTextInputDestroy(textInput);
  }

  void InputMethodRelay::onNewInputMethod(wl_listener* listener, void* data) {
    InputMethodRelay* self;
    self = wl_container_of(listener, self, m_newInputMethod);
    self->handleNewInputMethod(static_cast<wlr_input_method_v2*>(data));
  }

  void InputMethodRelay::onInputMethodCommit(wl_listener* listener, void* /*data*/) {
    InputMethodRelay* self;
    self = wl_container_of(listener, self, m_inputMethodCommit);
    self->handleInputMethodCommit();
  }

  void InputMethodRelay::onInputMethodGrabKeyboard(wl_listener* listener, void* data) {
    InputMethodRelay* self;
    self = wl_container_of(listener, self, m_inputMethodGrabKeyboard);
    self->handleInputMethodGrabKeyboard(static_cast<wlr_input_method_keyboard_grab_v2*>(data));
  }

  void InputMethodRelay::onInputMethodDestroy(wl_listener* listener, void* /*data*/) {
    InputMethodRelay* self;
    self = wl_container_of(listener, self, m_inputMethodDestroy);
    self->handleInputMethodDestroy();
  }
  void InputMethodRelay::onInputMethodNewPopup(wl_listener* listener, void* data) {
    InputMethodRelay* self;
    self = wl_container_of(listener, self, m_inputMethodNewPopup);
    self->handleInputMethodNewPopup(static_cast<wlr_input_popup_surface_v2*>(data));
  }

  void InputMethodRelay::onGrabDestroy(wl_listener* listener, void* /*data*/) {
    InputMethodRelay* self;
    self = wl_container_of(listener, self, m_grabDestroy);
    self->handleGrabDestroy();
  }
  void InputMethodRelay::onPopupDestroy(wl_listener* listener, void* /*data*/) {
    Popup* popup;
    popup = wl_container_of(listener, popup, destroy);
    popup->relay->handlePopupDestroy(popup);
  }

  void InputMethodRelay::onPopupSurfaceCommit(wl_listener* listener, void* /*data*/) {
    Popup* popup;
    popup = wl_container_of(listener, popup, surfaceCommit);
    popup->relay->updatePopupPosition(*popup);
  }

  void InputMethodRelay::onKeyboardFocusChange(wl_listener* listener, void* data) {
    InputMethodRelay* self;
    self = wl_container_of(listener, self, m_keyboardFocusChange);
    self->handleKeyboardFocusChange(data);
  }

  void InputMethodRelay::handleNewTextInput(wlr_text_input_v3* input) {
    if (input->seat != m_context.above.seat->wlr()) {
      return;
    }

    auto textInput = std::make_unique<TextInput>();
    textInput->relay = this;
    textInput->input = input;
    textInput->enable.notify = onTextInputEnable;
    wl_signal_add(&input->events.enable, &textInput->enable);
    textInput->commit.notify = onTextInputCommit;
    wl_signal_add(&input->events.commit, &textInput->commit);
    textInput->disable.notify = onTextInputDisable;
    wl_signal_add(&input->events.disable, &textInput->disable);
    textInput->destroy.notify = onTextInputDestroy;
    wl_signal_add(&input->events.destroy, &textInput->destroy);
    m_textInputs.push_back(std::move(textInput));
    updateTextInputFocus();
    refreshDictation();
  }

  void InputMethodRelay::handleTextInputDestroy(TextInput* input) {
    if (input->input->focused_surface != nullptr) {
      m_context.parts.magnifier->textCaret(input->input->focused_surface, nullptr);
    }
    // The object goes, and its preedit with it.
    static_cast<void>(m_dictation.leave(fieldId(input->input)));
    std::erase_if(m_textInputs, [input](const std::unique_ptr<TextInput>& entry) { return entry.get() == input; });
    updateActiveTextInput();
    refreshDictation();
  }

  void InputMethodRelay::handleNewInputMethod(wlr_input_method_v2* inputMethod) {
    if (inputMethod->seat != m_context.above.seat->wlr()) {
      return;
    }
    if (m_inputMethod != nullptr) {
      wlr_input_method_v2_send_unavailable(inputMethod);
      return;
    }

    m_inputMethod = inputMethod;
    m_context.keyboards.refreshLeds();
    m_inputMethodCommit.notify = onInputMethodCommit;
    wl_signal_add(&inputMethod->events.commit, &m_inputMethodCommit);
    m_inputMethodGrabKeyboard.notify = onInputMethodGrabKeyboard;
    wl_signal_add(&inputMethod->events.grab_keyboard, &m_inputMethodGrabKeyboard);
    m_inputMethodDestroy.notify = onInputMethodDestroy;
    wl_signal_add(&inputMethod->events.destroy, &m_inputMethodDestroy);
    m_inputMethodNewPopup.notify = onInputMethodNewPopup;
    wl_signal_add(&inputMethod->events.new_popup_surface, &m_inputMethodNewPopup);
    refreshTextInputFocus();
  }

  void InputMethodRelay::handleInputMethodCommit() {
    if (m_activeTextInput == nullptr) {
      return;
    }

    const wlr_input_method_v2_state& current = m_inputMethod->current;
    m_composing = current.preedit.text != nullptr && current.preedit.text[0] != '\0';
    // A done without a preedit removes the one the field shows, a dictation's too.
    const std::string& dictated = m_dictation.preeditOf(fieldId(m_activeTextInput));
    if (!m_composing && !dictated.empty()) {
      const auto end = static_cast<int32_t>(dictated.size());
      wlr_text_input_v3_send_preedit_string(m_activeTextInput, dictated.c_str(), end, end);
    } else if (current.preedit.text != nullptr) {
      wlr_text_input_v3_send_preedit_string(
          m_activeTextInput, current.preedit.text, current.preedit.cursor_begin, current.preedit.cursor_end
      );
    }
    if (current.commit_text != nullptr) {
      wlr_text_input_v3_send_commit_string(m_activeTextInput, current.commit_text);
    }
    if (current.delete_.before_length != 0 || current.delete_.after_length != 0) {
      wlr_text_input_v3_send_delete_surrounding_text(
          m_activeTextInput, current.delete_.before_length, current.delete_.after_length
      );
    }
    wlr_text_input_v3_send_done(m_activeTextInput);
    refreshDictation();
  }

  void InputMethodRelay::handleInputMethodGrabKeyboard(wlr_input_method_keyboard_grab_v2* grab) {
    wlr_keyboard* keyboard = m_context.above.seat->keyboard();
    const bool capturing =
        m_context.above.inputCapture != nullptr && (m_context.above.inputCapture->capabilities() & 1U) != 0;
    if (!capturing && keyboard != nullptr && grabForKeyboard(keyboard) == grab) {
      wlr_input_method_keyboard_grab_v2_set_keyboard(grab, keyboard);
    }
    removeListener(m_grabDestroy);
    m_grabDestroy.notify = onGrabDestroy;
    wl_signal_add(&grab->events.destroy, &m_grabDestroy);
  }

  void InputMethodRelay::handleGrabDestroy() {
    wlr_input_method_keyboard_grab_v2* grab = m_inputMethod != nullptr ? m_inputMethod->keyboard_grab : nullptr;
    removeListener(m_grabDestroy);
    if (grab != nullptr
        && grab->keyboard != nullptr
        && (m_context.above.inputCapture == nullptr || (m_context.above.inputCapture->capabilities() & 1U) == 0)) {
      wlr_seat* seat = m_context.above.seat->wlr();
      wlr_seat_set_keyboard(seat, grab->keyboard);
      wlr_seat_keyboard_notify_modifiers(seat, &grab->keyboard->modifiers);
    }
    m_context.keyboards.refreshLeds();
  }

  void InputMethodRelay::handleInputMethodDestroy() {
    removeListener(m_inputMethodCommit);
    removeListener(m_inputMethodGrabKeyboard);
    removeListener(m_inputMethodDestroy);
    removeListener(m_inputMethodNewPopup);
    removeListener(m_grabDestroy);
    m_inputMethod = nullptr;
    m_composing = false;
    m_context.keyboards.refreshLeds();
    refreshTextInputFocus();
  }
  void InputMethodRelay::handleInputMethodNewPopup(wlr_input_popup_surface_v2* popup) {
    auto entry = std::make_unique<Popup>();
    entry->relay = this;
    entry->popup = popup;
    entry->tree = wlr_scene_tree_create(m_context.model.layers.imPopup());
    wlr_scene_subsurface_tree_create(entry->tree, popup->surface);
    entry->destroy.notify = onPopupDestroy;
    wl_signal_add(&popup->events.destroy, &entry->destroy);
    entry->surfaceCommit.notify = onPopupSurfaceCommit;
    wl_signal_add(&popup->surface->events.commit, &entry->surfaceCommit);
    m_popups.push_back(std::move(entry));
    updatePopupPosition(*m_popups.back());
  }

  void InputMethodRelay::handlePopupDestroy(Popup* popup) {
    std::erase_if(m_popups, [popup](const std::unique_ptr<Popup>& entry) { return entry.get() == popup; });
  }

  void InputMethodRelay::handleKeyboardFocusChange(void* data) {
    auto* event = static_cast<wlr_seat_keyboard_focus_change_event*>(data);
    m_focusedSurface = event->new_surface;
    m_context.parts.magnifier->textFocusChanged();
    m_tap.focusMoved();
    refreshTextInputFocus();
    // Also between two windows without a text input, which changes no field.
    if (KeyboardLift* lift = m_context.parts.keyboardLift.get()) {
      lift->update();
    }
  }

  void InputMethodRelay::refreshTextInputFocus() {
    updateTextInputFocus();
    updateActiveTextInput();
    refreshDictation();
  }

  void InputMethodRelay::reportCaret(const wlr_text_input_v3& input) {
    if (input.focused_surface == nullptr) {
      return;
    }
    const bool has =
        input.current_enabled && (input.current.features & WLR_TEXT_INPUT_V3_FEATURE_CURSOR_RECTANGLE) != 0;
    m_context.parts.magnifier->textCaret(input.focused_surface, has ? &input.current.cursor_rectangle : nullptr);
  }

  void InputMethodRelay::updateTextInputFocus() {
    // Without an input method a text input still tells the magnifier where its caret is, takes dictated words, and tells
    // the large text never to magnify while a password field is focused.
    const bool wanted = followsTextInputs()
        || m_context.parts.magnifier->followsCaret()
        || m_dictation.running()
        || m_context.above.largeText != nullptr;
    for (const std::unique_ptr<TextInput>& textInput : m_textInputs) {
      wlr_surface* target = nullptr;
      if (wanted
          && m_focusedSurface != nullptr
          && wl_resource_get_client(textInput->input->resource) == wl_resource_get_client(m_focusedSurface->resource)) {
        target = m_focusedSurface;
      }
      if (textInput->input->focused_surface == target) {
        continue;
      }
      if (textInput->input->focused_surface != nullptr) {
        m_context.parts.magnifier->textCaret(textInput->input->focused_surface, nullptr);
        send(m_dictation.leave(fieldId(textInput->input)));
        wlr_text_input_v3_send_leave(textInput->input);
      }
      if (target != nullptr) {
        wlr_text_input_v3_send_enter(textInput->input, target);
      }
    }
  }

  wlr_text_input_v3* InputMethodRelay::focusedField() const {
    for (const std::unique_ptr<TextInput>& textInput : m_textInputs) {
      if (textInput->input->focused_surface != nullptr && textInput->input->current_enabled) {
        return textInput->input;
      }
    }
    return nullptr;
  }

  bool InputMethodRelay::focusedFieldSecret() const {
    const wlr_text_input_v3* field = focusedField();
    if (field == nullptr || (field->current.features & WLR_TEXT_INPUT_V3_FEATURE_CONTENT_TYPE) == 0) {
      return false;
    }
    const uint32_t purpose = field->current.content_type.purpose;
    return purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PASSWORD || purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PIN;
  }

  DictationTarget InputMethodRelay::dictationTarget() const {
    DictationTarget target;
    if (m_focusedSurface == nullptr) {
      return target;
    }
    target.surface = reinterpret_cast<uintptr_t>(m_focusedSurface);
    const wl_client* client = wl_resource_get_client(m_focusedSurface->resource);
    target.textInput = std::ranges::any_of(m_textInputs, [client](const std::unique_ptr<TextInput>& entry) {
      return wl_resource_get_client(entry->input->resource) == client;
    });
    if (const wlr_text_input_v3* field = focusedField()) {
      target.field = fieldId(field);
      target.secret = focusedFieldSecret();
      target.composing = m_composing;
      if ((field->current.features & WLR_TEXT_INPUT_V3_FEATURE_SURROUNDING_TEXT) != 0
          && field->current.surrounding.text != nullptr) {
        target.before = dictationBefore(
            field->current.surrounding.text, field->current.surrounding.cursor, field->current.surrounding.anchor
        );
      }
    }
    return target;
  }

  void InputMethodRelay::startDictation() {
    send(m_dictation.start(dictationTarget()));
    // Enters the text inputs when nothing else did, and tells the shell the state.
    refreshTextInputFocus();
  }

  void InputMethodRelay::endDictation() {
    if (!m_dictation.running()) {
      return;
    }
    send(m_dictation.end());
    publishDictation();
    refreshTextInputFocus();
  }

  void InputMethodRelay::dictatePreedit(std::string_view text) { send(m_dictation.preedit(text)); }

  void InputMethodRelay::dictateCommit(std::string_view text) { send(m_dictation.commit(text)); }

  void InputMethodRelay::refreshDictation() {
    if (!m_dictation.running()) {
      return;
    }
    send(m_dictation.retarget(dictationTarget()));
    publishDictation();
  }

  void InputMethodRelay::send(const Dictation::Edits& edits) {
    for (const DictationEdit& edit : edits) {
      if (edit.kind == DictationEdit::Kind::Type) {
        if (DesktopShellPart* shell = m_context.above.desktopShell.get()) {
          shell->insertText(edit.text);
        }
        continue;
      }
      const auto found = std::ranges::find_if(m_textInputs, [&edit](const std::unique_ptr<TextInput>& entry) {
        return fieldId(entry->input) == edit.field;
      });
      // A surface that was destroyed took its field with it.
      if (found == m_textInputs.end() || (*found)->input->focused_surface == nullptr) {
        continue;
      }
      wlr_text_input_v3* input = (*found)->input;
      if (edit.kind == DictationEdit::Kind::Commit) {
        wlr_text_input_v3_send_commit_string(input, edit.text.c_str());
      } else if (!edit.text.empty()) {
        const auto end = static_cast<int32_t>(edit.text.size());
        wlr_text_input_v3_send_preedit_string(input, edit.text.c_str(), end, end);
      }
      wlr_text_input_v3_send_done(input);
    }
  }

  void InputMethodRelay::publishDictation() {
    if (DesktopShellPart* shell = m_context.above.desktopShell.get(); shell != nullptr && m_dictation.announce()) {
      shell->setDictationState(m_dictation.state());
    }
  }

  void InputMethodRelay::updateActiveTextInput() {
    wlr_text_input_v3* candidate = followsTextInputs() ? focusedField() : nullptr;
    if (candidate == m_activeTextInput) {
      return;
    }
    m_composing = false;

    if (m_inputMethod != nullptr) {
      if (candidate != nullptr) {
        wlr_input_method_v2_send_activate(m_inputMethod);
      } else {
        wlr_input_method_v2_send_deactivate(m_inputMethod);
      }
      wlr_input_method_v2_send_done(m_inputMethod);
    }
    m_activeTextInput = candidate;
    if (m_activeTextInput != nullptr) {
      sendStateToInputMethod();
      updatePopupPositions();
    }
    reportTextInputState();
    textInputChanged();
  }

  bool InputMethodRelay::followsTextInputs() const {
    return m_inputMethod != nullptr
        || m_shellFollows
        || m_tap.follows((m_context.above.seat->wlr()->capabilities & WL_SEAT_CAPABILITY_TOUCH) != 0);
  }

  void InputMethodRelay::touchScreensChanged() {
    updateTextInputFocus();
    updateActiveTextInput();
  }

  void InputMethodRelay::followTextInputs(bool follow) {
    m_shellFollows = follow;
    updateTextInputFocus();
    updateActiveTextInput();
  }

  void InputMethodRelay::setTapContacts(uint32_t contacts) {
    m_tap.ask(contacts);
    refreshTextInputFocus();
  }

  void InputMethodRelay::penUsed() {
    if (m_tap.penUsed()) {
      refreshTextInputFocus();
    }
  }

  bool InputMethodRelay::tapDown(TextFieldTap::Contact contact, wlr_surface* surface, int32_t id, double x, double y) {
    return m_tap.down(contact, wl_resource_get_client(surface->resource), id, x, y, nowMs());
  }

  void InputMethodRelay::tapUp(int32_t id) {
    if (m_tap.up(id, nowMs(), activeField()) && m_context.above.desktopShell != nullptr) {
      m_context.above.desktopShell->sendTextInputTapped();
    }
  }

  std::optional<wlr_box> InputMethodRelay::caretInLayout() const {
    if (m_activeTextInput == nullptr
        || (m_activeTextInput->current.features & WLR_TEXT_INPUT_V3_FEATURE_CURSOR_RECTANGLE) == 0) {
      return std::nullopt;
    }
    return cursorRectInLayout();
  }

  void InputMethodRelay::caretMoved() {
    updatePopupPositions();
    reportTextInputState();
    if (const wlr_text_input_v3* input = focusedField()) {
      reportCaret(*input);
    }
  }

  void InputMethodRelay::textInputChanged() {
    const std::optional<TextFieldTap::Field> field = activeField();
    if (field.has_value() && m_tap.changed(nowMs(), *field) && m_context.above.desktopShell != nullptr) {
      m_context.above.desktopShell->sendTextInputTapped();
    }
    if (KeyboardLift* lift = m_context.parts.keyboardLift.get()) {
      lift->update();
    }
  }

  std::optional<TextFieldTap::Field> InputMethodRelay::activeField() const {
    if (m_activeTextInput == nullptr) {
      return std::nullopt;
    }
    TextFieldTap::Field field{.client = wl_resource_get_client(m_activeTextInput->resource)};
    if ((m_activeTextInput->current.features & WLR_TEXT_INPUT_V3_FEATURE_CURSOR_RECTANGLE) != 0) {
      if (const std::optional<wlr_box> rect = cursorRectInLayout()) {
        field.top = rect->y;
        field.height = rect->height;
      }
    }
    return field;
  }

  bool InputMethodRelay::commitText(std::string_view text) {
    if (m_activeTextInput == nullptr) {
      return false;
    }
    const std::string line(text);
    wlr_text_input_v3_send_commit_string(m_activeTextInput, line.c_str());
    wlr_text_input_v3_send_done(m_activeTextInput);
    return true;
  }

  void InputMethodRelay::reportTextInputState() {
    ReportedState state;
    if (m_activeTextInput != nullptr) {
      const wlr_text_input_v3_state& current = m_activeTextInput->current;
      state.enabled = true;
      if ((current.features & WLR_TEXT_INPUT_V3_FEATURE_CONTENT_TYPE) != 0) {
        state.purpose = current.content_type.purpose;
        state.hint = current.content_type.hint;
      }
      if (const std::optional<wlr_box> rect = cursorRectInLayout()) {
        state.rect = *rect;
        const Output* output = m_context.model.screens.at(rect->x, rect->y);
        wlr_box outputBox{};
        if (output != nullptr) {
          wlr_output_layout_get_box(m_context.model.screens.layout(), output->wlr(), &outputBox);
        }
        state.rect.x -= outputBox.x;
        state.rect.y -= outputBox.y;
      }
    }
    if (state == m_reported) {
      return;
    }
    m_reported = state;
    if (DesktopShellPart* shell = m_context.above.desktopShell.get()) {
      shell->setTextInputState(
          state.enabled, state.purpose, state.hint, state.rect.x, state.rect.y, state.rect.width, state.rect.height
      );
    }
  }

  void InputMethodRelay::sendStateToInputMethod() {
    if (m_inputMethod == nullptr || m_activeTextInput == nullptr) {
      return;
    }

    const wlr_text_input_v3_state& current = m_activeTextInput->current;
    // A client may first set surrounding text or content type in a commit after the one
    // that enables the text input (Chromium sends surrounding text that way). wlroots fixes
    // active_features at the enable commit, so check what the client has set instead, as
    // the cursor rectangle below already does.
    if ((current.features & WLR_TEXT_INPUT_V3_FEATURE_SURROUNDING_TEXT) != 0) {
      wlr_input_method_v2_send_surrounding_text(
          m_inputMethod, current.surrounding.text, current.surrounding.cursor, current.surrounding.anchor
      );
    }
    wlr_input_method_v2_send_text_change_cause(m_inputMethod, current.text_change_cause);
    if ((current.features & WLR_TEXT_INPUT_V3_FEATURE_CONTENT_TYPE) != 0) {
      wlr_input_method_v2_send_content_type(m_inputMethod, current.content_type.hint, current.content_type.purpose);
    }
    wlr_input_method_v2_send_done(m_inputMethod);
  }

  namespace {
    // A popup keeps its own tree: its surface can outlive it.
    wlr_scene_tree* sceneTreeOf(const wlr_xdg_surface& xdg) {
      return xdg.role == WLR_XDG_SURFACE_ROLE_POPUP ? andromeda::Popup::treeOf(xdg.surface)
                                                    : static_cast<wlr_scene_tree*>(xdg.data);
    }
  } // namespace

  std::optional<wlr_box> InputMethodRelay::cursorRectInLayout() const {
    if (m_activeTextInput == nullptr || m_focusedSurface == nullptr) {
      return std::nullopt;
    }

    wlr_box cursorRect{};
    if ((m_activeTextInput->current.features & WLR_TEXT_INPUT_V3_FEATURE_CURSOR_RECTANGLE) != 0) {
      cursorRect = m_activeTextInput->current.cursor_rectangle;
    }

    wlr_surface* root = wlr_surface_get_root_surface(m_focusedSurface);
    if (wlr_xdg_surface* xdg = root != nullptr ? wlr_xdg_surface_try_from_wlr_surface(root) : nullptr;
        xdg != nullptr && sceneTreeOf(*xdg) != nullptr) {
      wlr_scene_tree* tree = sceneTreeOf(*xdg);
      int lx = 0;
      int ly = 0;
      wlr_scene_node_coords(&tree->node, &lx, &ly);
      cursorRect.x += lx - xdg->geometry.x;
      cursorRect.y += ly - xdg->geometry.y;
    } else if (
        wlr_layer_surface_v1* layerSurface =
            root != nullptr ? wlr_layer_surface_v1_try_from_wlr_surface(root) : nullptr;
        layerSurface != nullptr && layerSurface->data != nullptr
    ) {
      auto* layer = static_cast<LayerHost*>(layerSurface->data);
      int lx = 0;
      int ly = 0;
      wlr_scene_node_coords(&layer->scene()->tree->node, &lx, &ly);
      cursorRect.x += lx;
      cursorRect.y += ly;
    } else {
      return std::nullopt;
    }
    return cursorRect;
  }

  void InputMethodRelay::updatePopupPosition(Popup& popup) {
    if (m_activeTextInput == nullptr || m_focusedSurface == nullptr || !popup.popup->surface->mapped) {
      return;
    }

    const std::optional<wlr_box> layoutRect = cursorRectInLayout();
    if (!layoutRect.has_value()) {
      return;
    }
    wlr_box cursorRect = *layoutRect;

    const Output* under = m_context.model.screens.at(cursorRect.x, cursorRect.y);
    wlr_output* output = under != nullptr ? under->wlr() : m_context.model.screens.preferred();
    if (output == nullptr) {
      return;
    }
    wlr_box outputBox{};
    wlr_output_layout_get_box(m_context.model.screens.layout(), output, &outputBox);

    wlr_xdg_positioner_rules rules{};
    rules.anchor_rect = cursorRect;
    rules.anchor = XDG_POSITIONER_ANCHOR_BOTTOM_LEFT;
    rules.gravity = XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT;
    rules.constraint_adjustment = static_cast<xdg_positioner_constraint_adjustment>(
        XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X
    );
    rules.size.width = popup.popup->surface->current.width;
    rules.size.height = popup.popup->surface->current.height;
    wlr_box popupBox{};
    wlr_xdg_positioner_rules_get_geometry(&rules, &popupBox);
    wlr_xdg_positioner_rules_unconstrain_box(&rules, &outputBox, &popupBox);
    wlr_scene_node_set_position(&popup.tree->node, popupBox.x, popupBox.y);

    wlr_box popupCursorRect{
        .x = cursorRect.x - popupBox.x,
        .y = cursorRect.y - popupBox.y,
        .width = cursorRect.width,
        .height = cursorRect.height,
    };
    wlr_input_popup_surface_v2_send_text_input_rectangle(popup.popup, &popupCursorRect);
  }

  void InputMethodRelay::updatePopupPositions() {
    for (const std::unique_ptr<Popup>& popup : m_popups) {
      updatePopupPosition(*popup);
    }
  }

} // namespace andromeda
