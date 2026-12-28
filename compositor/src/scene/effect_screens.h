#pragma once

#include <cstddef>

struct wlr_output;
struct wlr_scene_output;

namespace andromeda {

  struct EffectSlot;
  struct OutputIdentity;

  // What the effects ask of one screen. Output implements it.
  class EffectScreen {
  public:
    EffectScreen(const EffectScreen&) = delete;
    EffectScreen& operator=(const EffectScreen&) = delete;

    [[nodiscard]] virtual EffectSlot& screenEffectSlot() = 0;
    [[nodiscard]] virtual OutputIdentity identity() const = 0;
    [[nodiscard]] virtual wlr_scene_output* sceneOutput() const = 0;
    virtual void applyOutputEffects() = 0;
    virtual void scheduleAudioFrame() = 0;
    virtual void requestFrame() = 0;

  protected:
    EffectScreen() = default;
    ~EffectScreen() = default;
  };

  // Every screen, for the effects. Screens implements it; it reads by index, so the pointer path allocates nothing.
  class EffectScreens {
  public:
    EffectScreens(const EffectScreens&) = delete;
    EffectScreens& operator=(const EffectScreens&) = delete;

    [[nodiscard]] virtual size_t effectScreenCount() const = 0;
    [[nodiscard]] virtual EffectScreen& effectScreen(size_t index) const = 0;
    [[nodiscard]] virtual const wlr_output* outputUnder(double lx, double ly) const = 0;
    // `output` is the address of an Output, as EffectInstanceState names it.
    virtual void scheduleEffectFrame(const void* output) const = 0;

  protected:
    EffectScreens() = default;
    ~EffectScreens() = default;
  };

} // namespace andromeda
