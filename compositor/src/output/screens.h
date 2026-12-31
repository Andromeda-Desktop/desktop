#pragma once

#include "model/screen_list_port.h"
#include "scene/effect_screens.h"

#include <memory>
#include <span>
#include <string>
#include <vector>

struct wlr_box;
struct wlr_output;
struct wlr_output_layout;

namespace andromeda {

  class Output;
  struct ModelPorts;

  // Every output that exists and where it lies on the desktop. It answers lookups only: what an output's arrival or
  // removal means for windows, layer surfaces and the lock is Server's to order.
  class Screens final : public ScreenListPort, public EffectScreens {
  public:
    explicit Screens(const ModelPorts& ports);
    ~Screens();
    Screens(const Screens&) = delete;
    Screens& operator=(const Screens&) = delete;

    void setLayout(wlr_output_layout& layout) { m_layout = &layout; }
    // Null until the display exists.
    [[nodiscard]] wlr_output_layout* layout() const override { return m_layout; }

    [[nodiscard]] std::span<const std::unique_ptr<Output>> all() const override { return m_outputs; }
    void add(std::unique_ptr<Output> output);
    void remove(const Output& output);
    // The list stays readable afterwards: later teardown steps still ask it.
    void clear();

    [[nodiscard]] Output* fromWlr(wlr_output* output) const;
    // The output whose layout box holds the layout point, or nullptr in a gap between outputs.
    [[nodiscard]] Output* at(double lx, double ly) const override;
    [[nodiscard]] Output* fromName(const std::string& name) const;
    // The output under the pointer, or the first one on the desktop.
    [[nodiscard]] wlr_output* preferred() const;
    [[nodiscard]] wlr_box usableAreaAt(double lx, double ly, bool floats) const;

    [[nodiscard]] size_t effectScreenCount() const override { return m_outputs.size(); }
    [[nodiscard]] EffectScreen& effectScreen(size_t index) const override;
    [[nodiscard]] const wlr_output* outputUnder(double lx, double ly) const override;
    void scheduleEffectFrame(const void* output) const override;

  private:
    const ModelPorts& m_ports;
    wlr_output_layout* m_layout = nullptr;
    std::vector<std::unique_ptr<Output>> m_outputs;
  };

} // namespace andromeda
