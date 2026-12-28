#pragma once

#include <memory>
#include <vector>

class IpcService;
class PanelManager;
class PollSource;
class SettingsControl;
class ShellServices;
struct PointerEvent;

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
    virtual void setLocked(bool /*locked*/) {}
    virtual void outputsChanged() {}
    virtual void mediaChanged() {}
    virtual void compositorSettings(const SettingsControl& /*settings*/) {}
    virtual void addPollSources(std::vector<PollSource*>& /*sources*/) {}
    // The shell ends; the services still run.
    virtual void stop() {}
  };

  [[nodiscard]] std::vector<std::unique_ptr<Feature>> makeAll(ShellServices& services);

} // namespace shell_features
