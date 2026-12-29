#include "app/front_door.h"

#include "server/actions.h"
#include "server/front_door.h"
#include "server/ipc.h"
#include "server/ipc_commands.h"

#include <nlohmann/json.hpp>

namespace andromeda {
  namespace {
    class ServerFrontDoor final : public FrontDoor {
    public:
      explicit ServerFrontDoor(Server& server) : m_server(server) {}

      void listen(const std::string& waylandSocketName) override {
        m_ipc = std::make_unique<Ipc>(m_server, waylandSocketName);
      }
      void close() override { m_ipc.reset(); }
      bool rebind() override { return m_ipc != nullptr && m_ipc->rebind(); }

      void notify(Notice notice) override {
        if (m_ipc == nullptr) {
          return;
        }
        switch (notice) {
        case Notice::Theme:
          return m_ipc->notifyThemeChanged();
        case Notice::Overview:
          return m_ipc->notifyOverviewChanged();
        case Notice::KeyboardLayout:
          return m_ipc->notifyKeyboardLayoutChanged();
        case Notice::Windows:
          return m_ipc->notifyWindowsChanged();
        case Notice::Workspaces:
          return m_ipc->notifyWorkspacesChanged();
        case Notice::Submap:
          return m_ipc->notifySubmapChanged();
        case Notice::ScreenCast:
          return m_ipc->notifyScreenCastChanged();
        case Notice::Layers:
          return m_ipc->notifyLayersChanged();
        case Notice::Outputs:
          return m_ipc->notifyOutputsChanged();
        case Notice::ViewCommitted:
          return m_ipc->notifyViewCommitted();
        case Notice::SettleInputCleared:
          return m_ipc->notifySettleInputCleared();
        case Notice::ConfiguredWork:
          return m_ipc->notifyConfiguredWork();
        }
      }
      void notifyWorkspaceSlide(const WorkspaceGroup& group, double nowMsec) override {
        if (m_ipc != nullptr) {
          m_ipc->notifyWorkspaceSlide(group, nowMsec);
        }
      }
      void notifyOutputFrame(const Output& output) override {
        if (m_ipc != nullptr) {
          m_ipc->notifyOutputFrame(output);
        }
      }

      nlohmann::json runMessage(std::string_view action) override { return IpcCommands::msg(m_server, action); }
      bool hasAction(KeybindAction action) const override { return actionHandlerFor(action) != nullptr; }
      bool runAction(const Keybind& bind, std::string* error) override {
        return actionHandlerFor(bind.action)(m_server, bind, error);
      }
      nlohmann::json windows() override { return IpcCommands::windows(m_server, "")["ok"]; }

    private:
      Server& m_server;
      std::unique_ptr<Ipc> m_ipc;
    };
  } // namespace

  std::unique_ptr<FrontDoor> makeFrontDoor(Server& server) { return std::make_unique<ServerFrontDoor>(server); }

} // namespace andromeda
