#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <poll.h>
#include <string>
#include <vector>
#include "dbus/name_owner_watch.h"

class SystemBus;

namespace sdbus {
  class IProxy;
}

struct PolkitRequestIdentity {
  std::string kind;
  std::uint32_t uid = 0;
  std::string userName;
  std::string realName;
};

struct PolkitRequest {
  std::string actionId;
  std::string message;
  std::string iconName;
  std::string cookie;
  // The command a pkexec request runs (details "command_line", else "program"); empty for other callers.
  std::string commandLine;
  std::vector<PolkitRequestIdentity> identities;
  // The unix-user whose password the helper asks for.
  std::optional<std::uint32_t> activeUid;
};

// What pam_gaze last reported for the pending request (docs/face.md, P1-P6).
enum class PolkitFaceState { None, Looking, Verified, Failed };

class PolkitAgent {
public:
  using StateCallback = std::function<void()>;
  using ReadyCallback = std::function<void(bool ok, const std::string& error)>;

  explicit PolkitAgent(SystemBus& bus);
  ~PolkitAgent();

  PolkitAgent(const PolkitAgent&) = delete;
  PolkitAgent& operator=(const PolkitAgent&) = delete;

  // Kicks off asynchronous polkit session lookup + agent registration.
  // The ReadyCallback (if set) fires with true after each registration and with false when there will be none. A
  // registration that fails is tried again until it works.
  void start();
  [[nodiscard]] bool registered() const noexcept;

  void setStateCallback(StateCallback callback);
  void setReadyCallback(ReadyCallback callback);
  void submitResponse(const std::string& response);
  // Restarts the conversation as another offered unix-user.
  void selectIdentity(std::uint32_t uid);
  // Answers pam_gaze's confirmation request after a face match.
  void confirmFace();
  void cancelRequest();
  // The screen is locked: no request is shown, and none has a helper that could take a finger meant for the lock. The
  // shown one goes back to the front and asks from the start after the unlock.
  void setHeld(bool held);

  void addPollFds(std::vector<pollfd>& fds) const;
  [[nodiscard]] int pollTimeoutMs() const;
  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx);

  [[nodiscard]] bool hasPendingRequest() const noexcept;
  [[nodiscard]] PolkitRequest pendingRequest() const;
  [[nodiscard]] bool isResponseRequired() const noexcept;
  [[nodiscard]] bool responseVisible() const noexcept;
  [[nodiscard]] std::string inputPrompt() const;
  [[nodiscard]] std::string supplementaryMessage() const;
  [[nodiscard]] bool supplementaryIsError() const noexcept;
  [[nodiscard]] PolkitFaceState faceState() const noexcept;
  [[nodiscard]] bool faceConfirmPending() const noexcept;
  // True when the confirmation is the prompt itself, so a typed password cannot answer it.
  [[nodiscard]] bool faceConfirmIsPrompt() const noexcept;
  // pam_gaze on-request prompt: an empty answer asks for one face scan, a typed one is the password.
  [[nodiscard]] bool faceOnRequestPending() const noexcept;

private:
  void registerWithGaze();

  struct Impl;
  std::unique_ptr<Impl> m_impl;
  SystemBus& m_bus;
  NameOwnerWatch m_gazeOwner;
  std::unique_ptr<sdbus::IProxy> m_gaze;
};
