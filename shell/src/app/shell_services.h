#pragma once

#include <functional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

// Hands the screen to another person of this computer; asks first during a call.
struct UserSwitch {
  std::function<void(const std::string& login, const std::string& name)> to;
};

// Opens a password prompt in place of the open panel, and tells the features once no prompt or panel shows.
struct PromptHost {
  std::function<void(const char* panelId)> open;
  std::function<void()> screenFree;
};

// Ends this shell so that the unit starts it again.
struct ShellRestart {
  std::function<void()> now;
};

// What the shell's features share, found by type. The key needs no complete type, so a feature includes only the
// services it uses, and a new service rebuilds none of the others.
class ShellServices {
public:
  ShellServices() = default;
  ShellServices(const ShellServices&) = delete;
  ShellServices& operator=(const ShellServices&) = delete;

  template <typename T> void offer(T& service) {
    m_offers[&kKey<T>] = [&service]() -> void* { return &service; };
  }
  // For a service that comes and goes with the hardware or a bus: `now` gives null while it is not there.
  template <typename T> void offer(std::function<T*()> now) {
    m_offers[&kKey<T>] = [now = std::move(now)]() -> void* { return now(); };
  }

  // Null when nothing offers it, or while it is not there.
  template <typename T> [[nodiscard]] T* find() const {
    const auto offer = m_offers.find(&kKey<T>);
    return offer != m_offers.end() ? static_cast<T*>(offer->second()) : nullptr;
  }
  // For a service that is always there.
  template <typename T> [[nodiscard]] T& get() const {
    if (T* service = find<T>(); service != nullptr) {
      return *service;
    }
    throw std::logic_error(std::string("no shell service: ") + __PRETTY_FUNCTION__);
  }

private:
  template <typename T> static inline char kKey = 0;

  std::unordered_map<const void*, std::function<void*()>> m_offers;
};
