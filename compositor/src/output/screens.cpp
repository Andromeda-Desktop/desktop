#include "output/screens.h"

#include "model/model_ports.h"
#include "model/pointer_port.h"
#include "output/output.h"
#include "settings/identity.h"
#include "wlr.h"

#include <algorithm>
#include <utility>

namespace andromeda {

  Screens::Screens(const ModelPorts& ports) : m_ports(ports) {}

  Screens::~Screens() = default;

  void Screens::add(std::unique_ptr<Output> output) { m_outputs.push_back(std::move(output)); }

  void Screens::remove(const Output& output) {
    std::erase_if(m_outputs, [&output](const std::unique_ptr<Output>& entry) { return entry.get() == &output; });
  }

  void Screens::clear() { m_outputs.clear(); }

  Output* Screens::fromWlr(wlr_output* output) const {
    if (output == nullptr) {
      return nullptr;
    }
    if (output->data != nullptr) {
      return static_cast<Output*>(output->data);
    }
    for (const auto& entry : m_outputs) {
      if (entry->wlr() == output) {
        return entry.get();
      }
    }
    return nullptr;
  }

  Output* Screens::at(double lx, double ly) const { return fromWlr(wlr_output_layout_output_at(m_layout, lx, ly)); }

  Output* Screens::fromName(const std::string& name) const {
    for (const auto& entry : m_outputs) {
      // Disabled outputs are off the desktop: rules and keybinds must not be
      // able to address them, or windows and focus would land on a blank screen.
      if (entry->onDesktop() && outputNameMatch(entry->identity(), name) != OutputNameMatch::None) {
        return entry.get();
      }
    }
    return nullptr;
  }

  wlr_output* Screens::preferred() const {
    if (const auto pointer = m_ports.pointer->position()) {
      wlr_output* output = wlr_output_layout_output_at(m_layout, pointer->x, pointer->y);
      // An unplugged output is still in the layout, under the pointer, while its windows move away.
      if (output != nullptr && output->enabled && fromWlr(output) != nullptr) {
        return output;
      }
    }
    // Protocol-disabled outputs leave the layout, while DPMS-off outputs stay
    // mapped. Neither is a live focus, placement, or restoration target.
    for (const auto& entry : m_outputs) {
      if (entry->onDesktop()) {
        return entry->wlr();
      }
    }
    return nullptr;
  }

  wlr_box Screens::usableAreaAt(double lx, double ly, bool floats) const {
    wlr_output* output = wlr_output_layout_output_at(m_layout, lx, ly);
    if (output == nullptr) {
      output = preferred();
    }
    if (Output* out = fromWlr(output)) {
      wlr_box usable = floats ? out->floatingArea() : out->usableArea();
      if (usable.width > 0 && usable.height > 0) {
        return usable;
      }
    }

    wlr_box fullArea{};
    wlr_output_layout_get_box(m_layout, output, &fullArea);
    return fullArea;
  }

  EffectScreen& Screens::effectScreen(size_t index) const { return *m_outputs[index]; }

  const wlr_output* Screens::outputUnder(double lx, double ly) const {
    const Output* output = at(lx, ly);
    return output != nullptr ? output->wlr() : nullptr;
  }

  void Screens::scheduleEffectFrame(const void* output) const {
    for (const auto& entry : m_outputs) {
      if (entry.get() == output) {
        entry->scheduleEffectFrame();
      }
    }
  }

} // namespace andromeda
