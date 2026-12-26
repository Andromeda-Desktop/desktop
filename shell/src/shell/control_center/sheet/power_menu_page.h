#pragma once

#include "dbus/andromeda/people_service.h"
#include "shell/control_center/control_center_services.h"
#include "shell/control_center/sheet/sheet_page.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class Flex;
class Image;
class InputArea;
class Label;
class PeopleTile;

// Power menu (.agent/DESIGN.md "Power menu and session end", mockup power-menu.html section 0): who you are, the
// person to switch to, the Lock / Sleep / Restart / Shut Down tiles, then Log Out across the row. Opens from the bar's power and brand
// buttons, Super+Esc and Ctrl+Alt+Del.
class PowerMenuPage : public SheetPage {
public:
  explicit PowerMenuPage(const ControlCenterServices& services);
  ~PowerMenuPage() override;

  std::unique_ptr<Flex> create() override;
  void onClose() override;
  bool dismissTransientUi() override;
  bool handleKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) override;
  [[nodiscard]] float measureHeight(Renderer& renderer, float width);

private:
  void doLayout(Renderer& renderer, float contentWidth, float bodyHeight) override;
  void doUpdate(Renderer& renderer) override;
  [[nodiscard]] std::unique_ptr<Flex> makeTile(std::string_view glyph, const std::string& label, std::string action,
                                               float height, bool roundIcon, Label** labelOut = nullptr);
  [[nodiscard]] std::unique_ptr<Flex> makeUpdateTile();
  [[nodiscard]] std::unique_ptr<Flex> makeBlockerRow();
  void run(const std::string& action);
  void syncWho(Renderer& renderer);
  void syncState();
  void syncPeople();
  [[nodiscard]] bool updateOffered() const;

  ControlCenterServices m_services;
  Flex* m_rootLayout = nullptr;
  Image* m_avatar = nullptr;
  Label* m_subtitle = nullptr;
  std::string m_avatarPath;
  // Switch user (people_tile.h); the logins and states it shows, to rebuild it when they change.
  Flex* m_peopleHost = nullptr;
  std::unique_ptr<PeopleTile> m_people;
  std::vector<PeopleService::Person> m_peopleShown;
  Flex* m_updateRow = nullptr;
  Label* m_updateLabel = nullptr;
  Flex* m_blockerRow = nullptr;
  Label* m_blockerTitle = nullptr;
  Label* m_blockerBody = nullptr;
  Label* m_restartLabel = nullptr;
  InputArea* m_restartInput = nullptr;
  Label* m_shutdownLabel = nullptr;
  // Alt held: Restart becomes Restart to Firmware Setup (DESIGN.md).
  bool m_leftAlt = false;
  bool m_rightAlt = false;
  // Match the action to the label shown, not to a capability that can change before dispatch.
  bool m_restartToFirmware = false;
  bool m_watching = false;
};

// Runs a session action from any power surface: the firmware restart (toFirmware), the blocker queue for Restart and
// Shut Down, and the session-end overlay for Restart, Shut Down and Log Out.
void runSessionAction(std::string action, const ControlCenterServices& services, bool toFirmware = false);
