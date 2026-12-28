#pragma once

#include "core/log.h"

#include <functional>
#include <memory>
#include <string_view>
#include <utility>
#include <variant>

// A panel behind its id: a factory until the first build() makes the panel, which then stays. Main thread only.
template <typename P> class PanelSlot {
public:
  using Factory = std::function<std::unique_ptr<P>()>;

  explicit PanelSlot(Factory factory) : m_state(std::move(factory)) {}
  explicit PanelSlot(std::unique_ptr<P> panel) : m_state(std::move(panel)) {}

  [[nodiscard]] P* built() const noexcept {
    const auto* panel = std::get_if<std::unique_ptr<P>>(&m_state);
    return panel != nullptr ? panel->get() : nullptr;
  }

  // Null while its own factory runs, after seal(), and when the factory returns none (the next call asks it again).
  [[nodiscard]] P* build(std::string_view id) {
    auto* waiting = std::get_if<Factory>(&m_state);
    if (waiting == nullptr) {
      return built();
    }
    Factory factory = std::move(*waiting);
    m_state = std::monostate{};
    std::unique_ptr<P> panel = factory();
    if (panel == nullptr) {
      Logger("panel").warn("cannot build panel \"{}\"", id);
      m_state = std::move(factory);
      return nullptr;
    }
    Logger("panel").debug("built panel \"{}\"", id);
    m_state = std::move(panel);
    return built();
  }

  // Teardown began: a panel not built by now never is.
  void seal() {
    if (std::holds_alternative<Factory>(m_state)) {
      m_state = std::monostate{};
    }
  }

  // Hands the built panel over; the slot stays empty.
  [[nodiscard]] std::unique_ptr<P> release() {
    auto* panel = std::get_if<std::unique_ptr<P>>(&m_state);
    return panel != nullptr ? std::exchange(*panel, nullptr) : nullptr;
  }

private:
  std::variant<std::monostate, Factory, std::unique_ptr<P>> m_state;
};
