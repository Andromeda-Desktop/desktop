#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>

struct wl_display;
struct wlr_backend;
struct wlr_renderer;
struct wlr_session;

namespace andromeda {

  struct DrmSettings;

  // Owns backend selection, hotplug handling, and the GPU exclusions fixed at startup.
  class BackendManager {
  public:
    [[nodiscard]] static std::unique_ptr<BackendManager> create(wl_display* display, const DrmSettings& config);
    ~BackendManager();

    BackendManager(const BackendManager&) = delete;
    BackendManager& operator=(const BackendManager&) = delete;

    [[nodiscard]] wlr_backend* backend() const;
    [[nodiscard]] wlr_session* session() const;
    [[nodiscard]] wlr_renderer* createRenderer();
    [[nodiscard]] bool verifyOpenDevices(std::string_view context);
    void markStarted();
    void setDrmBackendRemovedHandler(std::function<void(const wlr_backend*)> handler);
    [[nodiscard]] bool activateHandoffSession();
    // Closes every DRM card but the primary one before a sleep. A driver that is slow or stuck in its own resume (the
    // NVIDIA driver blocks every modeset call until it is done) would otherwise block this process, and logind's
    // session switch with it, on a card the session can do without.
    void closeSecondaryCards();
    // Adds the closed cards again, as a hotplug does. Only while the session is active and no driver resumes any more.
    // A card that askSecondaryCards() still asks waits for its answer.
    void reopenSecondaryCards();
    void reopenSecondaryCard(const std::string& node);
    // Asks each closed card for its connectors, in a child process that a stuck driver can block. The handler gets the
    // node and whether the card answered.
    void askSecondaryCards();
    void setSecondaryCardHandler(std::function<void(const std::string& node, bool answers)> handler);

  private:
    class Impl;
    explicit BackendManager(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> m_impl;
  };

} // namespace andromeda
