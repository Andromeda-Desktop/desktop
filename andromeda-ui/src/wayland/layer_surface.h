#pragma once

#include "wayland/surface.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

struct wl_output;
struct wl_surface;
struct zwlr_layer_surface_v1;

enum class LayerShellLayer : std::uint32_t {
  Background = 0,
  Bottom = 1,
  Top = 2,
  Overlay = 3,
};

enum class LayerShellKeyboard : std::uint32_t {
  None = 0,
  Exclusive = 1,
  OnDemand = 2,
};

[[nodiscard]] LayerShellLayer layerShellLayerFromConfig(std::string_view layer);

// Sets a layer surface's keyboard interactivity and commits its wl_surface.
void setLayerKeyboardInteractivity(zwlr_layer_surface_v1* layerSurface, wl_surface* surface, LayerShellKeyboard mode);

namespace LayerShellAnchor {
  inline constexpr std::uint32_t Top = 1;
  inline constexpr std::uint32_t Bottom = 2;
  inline constexpr std::uint32_t Left = 4;
  inline constexpr std::uint32_t Right = 8;
} // namespace LayerShellAnchor

struct LayerSurfaceConfig {
  std::string nameSpace = "andromeda";
  LayerShellLayer layer = LayerShellLayer::Top;
  std::uint32_t anchor = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::int32_t exclusiveZone = 0;
  std::int32_t marginTop = 0;
  std::int32_t marginRight = 0;
  std::int32_t marginBottom = 0;
  std::int32_t marginLeft = 0;
  LayerShellKeyboard keyboard = LayerShellKeyboard::None;
  std::uint32_t defaultWidth = 1920;
  std::uint32_t defaultHeight = 0;
  bool prewarmBlur = false;
  // Role glass it opens with, told to the compositor before the surface draws.
  std::optional<OpeningGlass> opening{};
  // See Surface::setOwner.
  std::source_location owner = std::source_location::current();
};

class LayerSurface : public WaylandSurface {
public:
  LayerSurface(WaylandConnection& connection, LayerSurfaceConfig config);
  ~LayerSurface() override;

  bool initialize() override;
  bool initialize(wl_output* output);
  [[nodiscard]] zwlr_layer_surface_v1* layerSurface() const noexcept override { return m_layerSurface; }

  // True while it reserves screen space on `output` that the compositor may not have applied yet: that takes a mapped
  // surface and then one more compositor frame.
  [[nodiscard]] bool reservationPending(const wl_output* output) const noexcept;

  // Requests a new surface size from the compositor. The compositor will
  // respond with a configure event, which triggers the configure callback.
  void requestSize(std::uint32_t width, std::uint32_t height);
  // Re-anchors the surface and sets its requested size in one commit. A 0 extent must be paired
  // with anchors on both edges of that axis, as layer-shell requires.
  void setAnchorAndSize(std::uint32_t anchor, std::uint32_t width, std::uint32_t height);
  void setLayer(LayerShellLayer layer);
  void setMargins(std::int32_t top, std::int32_t right, std::int32_t bottom, std::int32_t left);
  void setExclusiveZone(std::int32_t exclusiveZone);
  void setClickThrough(bool clickThrough);
  void setKeyboardInteractivity(LayerShellKeyboard mode);
  void setClosedCallback(std::function<void()> callback);
  // The mode on the wire: the owner's mode, raised from None to OnDemand while a popup holds the keyboard lend.
  [[nodiscard]] LayerShellKeyboard keyboardInteractivity() const noexcept;
  // A popup inherits its layer parent's keyboard interactivity: a None layer (bar) is OnDemand while lent.
  void setPopupKeyboardFocus(bool lend) override;
  [[nodiscard]] bool isShellLayer() const noexcept override { return true; }
  [[nodiscard]] std::uint32_t anchor() const noexcept { return m_config.anchor; }
  [[nodiscard]] std::int32_t exclusiveZone() const noexcept { return m_config.exclusiveZone; }
  [[nodiscard]] std::int32_t marginTop() const noexcept { return m_config.marginTop; }
  [[nodiscard]] std::int32_t marginRight() const noexcept { return m_config.marginRight; }
  [[nodiscard]] std::int32_t marginBottom() const noexcept { return m_config.marginBottom; }
  [[nodiscard]] std::int32_t marginLeft() const noexcept { return m_config.marginLeft; }

  static void handleConfigure(
      void* data, zwlr_layer_surface_v1* layerSurface, std::uint32_t serial, std::uint32_t width, std::uint32_t height
  );
  static void handleClosed(void* data, zwlr_layer_surface_v1* layerSurface);

private:
  void applyInputRegion();
  void sendKeyboardInteractivity(LayerShellKeyboard before);
  void onFrameCallbackDone() override;
  [[nodiscard]] bool wantsFrameDone() const override { return reservationPending(m_output); }

  LayerSurfaceConfig m_config;
  wl_output* m_output = nullptr;
  // Frame callbacks answered since the first present: the second comes from a frame that began after the map, so
  // the compositor has arranged for it.
  static constexpr int kFramesToReserve = 2;
  int m_framesShown = 0;
  bool m_keyboardLent = false;
  zwlr_layer_surface_v1* m_layerSurface = nullptr;
  std::function<void()> m_closedCallback;
  // The closed callback runs deferred, out of the Wayland event, and only while this surface lives: an owner that
  // replaced the surface in between never gets the old surface's close.
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  bool m_clickThrough = false;
};
