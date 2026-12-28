#include "output/screens.h"

#include "model/model_ports.h"
#include "model/pointer_port.h"
#include "output/identity.h"
#include "output/output.h"
#include "wlr.h"
#include "workspace/displaced_workspace.h"
#include "workspace/workspace.h"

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

  std::expected<Workspace*, std::string>
  Screens::workspaceNamed(std::string_view name, WorkspaceGroup* preferred, std::string_view outputName) const {
    const auto hasName = [name](const Workspace* workspace) { return workspace->named() && workspace->name() == name; };
    const auto groupHasName = [&hasName](const WorkspaceGroup* group) {
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (hasName(group->workspaceAt(index))) {
          return true;
        }
      }
      return false;
    };
    const auto ambiguous = [name, outputName]() -> std::expected<Workspace*, std::string> {
      const bool numeric =
          !name.empty() && std::ranges::all_of(name, [](char value) { return value >= '0' && value <= '9'; });
      const std::string token = numeric ? "\"" + std::string(name) + "\"" : std::string(name);
      return std::unexpected(
          "ambiguous workspace: "
          + std::string(name)
          + (outputName.empty() ? "" : " on output " + std::string(outputName))
          + " (qualify it as "
          + token
          + "/<output>; displaced names accept their original output)"
      );
    };
    if (!outputName.empty()) {
      if (Output* output = fromName(std::string(outputName))) {
        WorkspaceGroup* group = output->workspaceGroup();
        if (group == nullptr) {
          return std::unexpected("output has no workspace group: " + std::string(outputName));
        }
        if (Workspace* workspace = group->workspaceNamed(name)) {
          return workspace;
        }
        if (groupHasName(group)) {
          return ambiguous();
        }
        return std::unexpected("unknown workspace on output " + std::string(outputName) + ": " + std::string(name));
      }

      Workspace* target = nullptr;
      for (const auto& output : m_outputs) {
        if (!output->wlr()->enabled || output->workspaceGroup() == nullptr) {
          continue;
        }
        WorkspaceGroup* group = output->workspaceGroup();
        for (size_t index = 0; index < group->workspaceCount(); ++index) {
          Workspace* workspace = group->workspaceAt(index);
          const auto& origin = workspace->displacedWorkspace();
          if (!hasName(workspace)
              || !origin
              || outputNameMatch(origin->identity(), outputName) == OutputNameMatch::None) {
            continue;
          }
          if (target != nullptr) {
            return ambiguous();
          }
          target = workspace;
        }
      }
      if (target != nullptr) {
        return target;
      }
      return std::unexpected("unknown output: " + std::string(outputName));
    }

    Workspace* target = nullptr;
    Workspace* preferredMatch = nullptr;
    bool multiple = false;
    for (const auto& output : m_outputs) {
      if (!output->wlr()->enabled || output->workspaceGroup() == nullptr) {
        continue;
      }
      WorkspaceGroup* group = output->workspaceGroup();
      Workspace* match = group->workspaceNamed(name);
      if (group == preferred) {
        preferredMatch = match;
      }
      if (match == nullptr) {
        // A group with several same-named refugees still participates in global ambiguity.
        multiple |= groupHasName(group);
        continue;
      }
      if (target != nullptr) {
        multiple = true;
      } else {
        target = match;
      }
    }
    if (multiple) {
      return preferredMatch != nullptr ? std::expected<Workspace*, std::string>(preferredMatch) : ambiguous();
    }
    if (target != nullptr) {
      return target;
    }
    return std::unexpected("unknown workspace: " + std::string(name));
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

} // namespace andromeda
