#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

class IpcService;
class PanelManager;
class PollSource;
class SettingsControl;
class ShellServices;
struct KeyboardEvent;
struct LockKeysState;
struct PointerEvent;
struct wl_surface;

namespace shell_features {

  // One part of the shell that nothing else names. It lives in app/features/<name>.cpp, which defines
  // shell_features::<name>(), and stands in _shell_features of meson.build. The order there is the order of every call
  // here; only stop() runs it backwards.
  class Feature {
  public:
    Feature() = default;
    virtual ~Feature() = default;
    Feature(const Feature&) = delete;
    Feature& operator=(const Feature&) = delete;

    // Before the bar and the dock are set up.
    virtual void registerPanels(PanelManager& /*panels*/) {}
    // Every surface is set up and none is drawn yet.
    virtual void start() {}
    virtual void registerIpc(IpcService& /*ipc*/) {}
    // Whether it took the event. Never called while the screen is locked.
    virtual bool pointer(const PointerEvent& /*event*/) { return false; }
    // Like pointer(), between the tray menu and the settings window.
    virtual bool menuPointer(const PointerEvent& /*event*/) { return false; }
    // Like pointer(), after every surface; never swallows the event.
    virtual void cornerPointer(const PointerEvent& /*event*/) {}
    // Whether `focus`, the surface with the keyboard, is its own; it has handled the key then.
    virtual bool key(wl_surface* /*focus*/, const KeyboardEvent& /*event*/) { return false; }
    virtual void setLocked(bool /*locked*/) {}
    // After the unlock hooks and failed-unlock notice ran.
    virtual void afterUnlock() {}
    // Its panel opens by itself when the shell starts, so no other panel does.
    [[nodiscard]] virtual bool opensAtStart() const { return false; }
    // A password prompt opens in the place of the open panel.
    virtual void promptOpens() {}
    // A panel or a password prompt went, and no other is open.
    virtual void screenFree() {}
    virtual void outputsChanged() {}
    virtual void mediaChanged() {}
    virtual void audioChanged() {}
    virtual void volumePreview(bool /*isInput*/, std::uint32_t /*id*/, float /*volume*/, bool /*muted*/) {}
    virtual void brightnessChanged() {}
    virtual void holdBrightnessDisplay(std::chrono::milliseconds /*duration*/) {}
    virtual void brightnessBatch(bool /*begin*/) {}
    virtual void keyboardBacklightChanged() {}
    virtual void lockKeysChanged(const LockKeysState& /*previous*/, const LockKeysState& /*current*/) {}
    virtual void keyboardLayoutChanged() {}
    virtual void trayChanged() {}
    virtual void clearPromptInput() {}
    virtual void syncAuthPrompt() {}
    virtual void syncVpnPrompt() {}
    virtual void softwareUpdatesChanged() {}
    virtual void clipboardChanged() {}
    // A plugin was turned on or off, or its settings or files changed.
    virtual void pluginsChanged() {}
    virtual void compositorSettings(const SettingsControl& /*settings*/) {}
    virtual void addPollSources(std::vector<PollSource*>& /*sources*/) {}
    // The shell ends; the services still run.
    virtual void stop() {}
  };

  [[nodiscard]] std::vector<std::unique_ptr<Feature>> makeAll(ShellServices& services);

} // namespace shell_features
