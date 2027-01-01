#include "compositors/andromeda/andromeda_keyboard_backend.h"

#include "compositors/andromeda/andromeda_runtime.h"

#include <utility>

namespace {

  std::optional<KeyboardLayoutState> parseLayoutState(const nlohmann::json& response) {
    if (!response.is_object()) {
      return std::nullopt;
    }

    const auto namesIt = response.find("names");
    const auto currentIt = response.find("current_index");
    if (namesIt == response.end()
        || !namesIt->is_array()
        || currentIt == response.end()
        || !currentIt->is_number_integer()) {
      return std::nullopt;
    }

    KeyboardLayoutState state;
    state.currentIndex = currentIt->get<int>();
    state.names.reserve(namesIt->size());
    for (const auto& entry : *namesIt) {
      if (!entry.is_string()) {
        return std::nullopt;
      }
      state.names.push_back(entry.get<std::string>());
    }

    if (state.currentIndex < 0 || state.currentIndex >= static_cast<int>(state.names.size())) {
      return std::nullopt;
    }
    const auto passwordIt = response.find("password_index");
    if (passwordIt != response.end() && passwordIt->is_number_integer()) {
      const int index = passwordIt->get<int>();
      if (index >= 0 && index < static_cast<int>(state.names.size())) {
        state.passwordIndex = index;
      }
    }
    return state;
  }

} // namespace

AndromedaKeyboardBackend::AndromedaKeyboardBackend(compositors::andromeda::AndromedaRuntime& runtime)
    : compositors::andromeda::AndromedaEventHandler(runtime, {"keyboard_layout"}) {}

bool AndromedaKeyboardBackend::isAvailable() const noexcept { return m_runtime.available(); }

bool AndromedaKeyboardBackend::cycleLayout() const {
  if (!isAvailable()) {
    return false;
  }
  m_layoutCached = false;
  return m_runtime.requestAction("keyboard-layout-next");
}

bool AndromedaKeyboardBackend::setLayout(const std::string& name) const {
  m_layoutCached = false;
  return isAvailable() && m_runtime.requestAction("keyboard-layout-set:" + name);
}

std::optional<KeyboardLayoutState> AndromedaKeyboardBackend::layoutState() const {
  if (!isAvailable()) {
    return std::nullopt;
  }

  const bool cacheable = m_completeEvents && m_runtime.pollFd() >= 0;
  if (cacheable && m_layoutCached) {
    return m_cachedLayout;
  }

  const auto response = m_runtime.commandResult("keyboard-layouts");
  if (!response.has_value()) {
    // A lost reply is not evidence of absence; only the compositor's explicit answer is cacheable.
    if (cacheable && response.error() == "no keyboard") {
      m_cachedLayout.reset();
      m_layoutCached = true;
    }
    return std::nullopt;
  }
  const auto state = parseLayoutState(*response);
  if (cacheable && state.has_value()) {
    m_cachedLayout = state;
    m_layoutCached = true;
  }
  return state;
}

std::optional<std::string> AndromedaKeyboardBackend::currentLayoutName() const {
  const auto state = layoutState();
  if (!state.has_value() || state->currentIndex < 0 || state->currentIndex >= static_cast<int>(state->names.size())) {
    return std::nullopt;
  }
  return state->names[static_cast<std::size_t>(state->currentIndex)];
}

void AndromedaKeyboardBackend::setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }

void AndromedaKeyboardBackend::handleEvent(std::string_view event, const nlohmann::json& data) {
  if (event != "keyboard_layout") {
    return;
  }
  // Only a compositor that reports absent keyboards as well as present ones can invalidate every cached state.
  const auto available = data.is_object() ? data.find("available") : data.end();
  m_completeEvents = false;
  if (available != data.end() && available->is_boolean()) {
    if (available->get<bool>()) {
      m_completeEvents = parseLayoutState(data).has_value();
    } else {
      const auto names = data.find("names");
      const auto current = data.find("current_index");
      m_completeEvents = names != data.end() && names->is_array() && names->empty()
          && current != data.end() && current->is_number_integer() && *current == -1;
    }
  }
  m_layoutCached = false;
  // The next query reads the latest state, even if multiple event snapshots are already queued.
  if (m_changeCallback) {
    m_changeCallback();
  }
}

void AndromedaKeyboardBackend::handleStreamReset() {
  m_completeEvents = false;
  m_layoutCached = false;
  m_cachedLayout.reset();
}
