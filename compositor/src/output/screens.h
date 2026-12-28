#pragma once

#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct wlr_box;
struct wlr_output;
struct wlr_output_layout;

namespace andromeda {

  class Output;
  class Workspace;
  class WorkspaceGroup;
  struct ModelPorts;

  // Every output that exists and where it lies on the desktop. It answers lookups only: what an output's arrival or
  // removal means for windows, layer surfaces and the lock is Server's to order.
  class Screens {
  public:
    explicit Screens(const ModelPorts& ports);
    ~Screens();
    Screens(const Screens&) = delete;
    Screens& operator=(const Screens&) = delete;

    void setLayout(wlr_output_layout& layout) { m_layout = &layout; }
    // Null until the display exists.
    [[nodiscard]] wlr_output_layout* layout() const { return m_layout; }

    [[nodiscard]] std::span<const std::unique_ptr<Output>> all() const { return m_outputs; }
    void add(std::unique_ptr<Output> output);
    void remove(const Output& output);
    // The list stays readable afterwards: later teardown steps still ask it.
    void clear();

    [[nodiscard]] Output* fromWlr(wlr_output* output) const;
    // The output whose layout box holds the layout point, or nullptr in a gap between outputs.
    [[nodiscard]] Output* at(double lx, double ly) const;
    [[nodiscard]] Output* fromName(const std::string& name) const;
    // The output under the pointer, or the first one on the desktop.
    [[nodiscard]] wlr_output* preferred() const;
    [[nodiscard]] wlr_box usableAreaAt(double lx, double ly, bool floats) const;
    // Named workspaces on enabled outputs, with native local names taking precedence over displaced ones. A qualifier
    // for an unavailable output identifies a displaced workspace's original output; positions remain output-local.
    [[nodiscard]] std::expected<Workspace*, std::string>
    workspaceNamed(std::string_view name, WorkspaceGroup* preferred = nullptr, std::string_view output = {}) const;

  private:
    const ModelPorts& m_ports;
    wlr_output_layout* m_layout = nullptr;
    std::vector<std::unique_ptr<Output>> m_outputs;
  };

} // namespace andromeda
