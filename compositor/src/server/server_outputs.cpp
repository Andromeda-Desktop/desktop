#include "config/config.h"
#include "config/resolve.h"
#include "core/dirty.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "output/display_store.h"
#include "output/identity.h"
#include "output/output.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>

namespace andromeda {

  namespace {
    constexpr Logger kLog("output");
  } // namespace

  namespace {
    // The size a virtual output gets without a requested mode: what the backend gives the ones from
    // WLR_HEADLESS_OUTPUTS.
    constexpr unsigned int kHeadlessWidth = 1280;
    constexpr unsigned int kHeadlessHeight = 720;

    wlr_backend* headlessBackend(wlr_backend* backend) {
      if (backend == nullptr || wlr_backend_is_headless(backend)) {
        return backend;
      }
      if (!wlr_backend_is_multi(backend)) {
        return nullptr;
      }
      wlr_backend* headless = nullptr;
      wlr_multi_for_each_backend(
          backend,
          [](wlr_backend* candidate, void* data) {
            if (wlr_backend_is_headless(candidate)) {
              *static_cast<wlr_backend**>(data) = candidate;
            }
          },
          &headless
      );
      return headless;
    }
  } // namespace

  std::string
  Server::createHeadlessOutput(const std::string& name, std::optional<OutputMode> mode, std::string* error) {
    if (!validVirtualOutputName(name)) {
      *error = "invalid output name: " + name + " (use letters, digits, '-', '_' and '.')";
      return {};
    }
    wlr_backend* headless = headlessBackend(m_backend);
    if (headless == nullptr) {
      *error = "no headless backend in this session";
      return {};
    }
    for (const auto& output : m_outputs) {
      if (outputNameMatch(output->identity(), name) != OutputNameMatch::None) {
        *error = "output already exists: " + name;
        return {};
      }
    }
    const unsigned int width = mode.has_value() ? static_cast<unsigned int>(mode->width) : kHeadlessWidth;
    const unsigned int height = mode.has_value() ? static_cast<unsigned int>(mode->height) : kHeadlessHeight;
    m_pendingOutputName = name;
    m_pendingOutputMode = mode;
    wlr_output* output = wlr_headless_add_output(headless, width, height);
    m_pendingOutputName.clear();
    m_pendingOutputMode.reset();
    if (output == nullptr) {
      *error = "failed to create a headless output";
      return {};
    }
    return output->name != nullptr ? output->name : "";
  }

  bool Server::destroyOutput(const std::string& name, std::string* error) {
    for (const auto& output : m_outputs) {
      if (output->wlr()->name != nullptr && name == output->wlr()->name) {
        // A destroyed DRM or nested output does not come back until the monitor is reconnected.
        if (!wlr_output_is_headless(output->wlr())) {
          *error = "not a virtual output: " + name;
          return false;
        }
        wlr_output_destroy(output->wlr());
        return true;
      }
    }
    *error = "unknown output: " + name;
    return false;
  }

  void Server::arrangeLayers(wlr_output* output) {
    if (Output* out = outputFromWlr(output)) {
      out->markDirty(Dirty::LayerArrange);
    }
  }

  void Server::refreshSurfaceScales() {
    for (const auto& view : m_registry.all()) {
      view->notifyOutputScale();
    }
    for (const auto& layer : m_layerSurfaces) {
      layer->notifyOutputScale();
    }
  }

  void Server::applyConfiguredMirrors() {
    for (const auto& output : m_outputs) {
      const OutputRule* rule = findOutputRule(config(), output->identity());
      Output* source = nullptr;
      if (rule != nullptr && rule->mirror) {
        for (const auto& candidate : m_outputs) {
          if (candidate != output
              && candidate->mirrorSource() == nullptr
              && outputNameMatch(candidate->identity(), *rule->mirror) != OutputNameMatch::None) {
            source = candidate.get();
            break;
          }
        }
      }
      if (output->mirrorSource() != source) {
        if (source != nullptr) {
          reassignOutputViews(output.get(), source, true);
        }
        output->setMirrorSource(source);
      }
    }
  }

  void Server::setOutputMirror(Output& target, Output* source) {
    if (source != nullptr) {
      reassignOutputViews(&target, source, true);
    }
    target.setMirrorSource(source);
    const std::string targetName = savedOutputName(target.identity());
    if (configOwnedOutput(config(), configRootOutputTables(), target.identity()).sets("mirror")) {
      kLog.info(
          "output '{}': {} sets mirror; not saving it to displays.toml", targetName,
          configRootPath().filename().string()
      );
      return;
    }
    const std::optional<std::filesystem::path> file = includedDisplaysFile();
    if (!file.has_value()) {
      kLog.warn("{} does not include displays.toml; mirror state is not saved", configRootPath().filename().string());
      return;
    }
    const std::optional<std::string> saved =
        source != nullptr ? std::optional{savedOutputName(source->identity())} : std::nullopt;
    saveMirror(*file, targetName, saved, [path = *file](bool ok) {
      if (!ok) {
        kLog.warn("failed to save mirror state to '{}'", path.string());
      }
    });
  }

  void Server::refreshOutputPolicies() {
    for (const auto& output : m_outputs) {
      output->updateVrr();
      output->updateHdr();
    }
  }

  wlr_output* Server::preferredOutput() const {
    wlr_output* output = wlr_output_layout_output_at(m_outputLayout, m_cursor->wlr()->x, m_cursor->wlr()->y);
    // An unplugged output is still in the layout, under the pointer, while its windows move away.
    if (output != nullptr && output->enabled && outputFromWlr(output) != nullptr) {
      return output;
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

  Output* Server::outputFromWlr(wlr_output* output) const {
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

  Output* Server::outputAt(double lx, double ly) const {
    return outputFromWlr(wlr_output_layout_output_at(m_outputLayout, lx, ly));
  }

  Output* Server::outputFromName(const std::string& name) const {
    for (const auto& entry : m_outputs) {
      // Disabled outputs are off the desktop: rules and keybinds must not be
      // able to address them, or windows and focus would land on a blank screen.
      if (entry->onDesktop() && outputNameMatch(entry->identity(), name) != OutputNameMatch::None) {
        return entry.get();
      }
    }
    return nullptr;
  }

  std::expected<Workspace*, std::string>
  Server::resolveNamedWorkspace(std::string_view name, WorkspaceGroup* preferred, std::string_view outputName) const {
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
      if (Output* output = outputFromName(std::string(outputName))) {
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

  Output* Server::focusedOutput() const {
    wlr_surface* surface = m_seat->wlr()->keyboard_state.focused_surface;
    if (surface == nullptr) {
      return nullptr;
    }
    if (View* view = View::fromSurface(surface);
        view != nullptr && view->workspace() != nullptr && view->workspace()->group() != nullptr) {
      return view->workspace()->group()->output();
    }
    if (LayerSurface* layer = LayerSurface::fromSurface(surface)) {
      return layer->output();
    }
    return nullptr;
  }

  wlr_box Server::usableAreaAt(double lx, double ly, bool floats) const {
    wlr_output* output = wlr_output_layout_output_at(m_outputLayout, lx, ly);
    if (output == nullptr) {
      output = preferredOutput();
    }
    if (Output* out = outputFromWlr(output)) {
      wlr_box usable = floats ? out->floatingArea() : out->usableArea();
      if (usable.width > 0 && usable.height > 0) {
        return usable;
      }
    }

    wlr_box fullArea{};
    wlr_output_layout_get_box(m_outputLayout, output, &fullArea);
    return fullArea;
  }

} // namespace andromeda
