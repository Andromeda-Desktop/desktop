#pragma once

#include "shell/desktop/clock_model.h"
#include "shell/desktop/widget_layout.h"
#include "shell/desktop_layer/edit/widget_edit_session.h"
#include "shell/editor/clock_samples.h"
#include "shell/editor/editor_chrome.h"
#include "shell/editor/picture_shelf.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class ConfigService;
class DesktopWidgetsHost;
class WaylandConnection;

// What the editor's tools show and do on the desktop: its wallpaper and its clock, as steps of the edit session. The
// Widgets tab is the overlay's own.
class DesktopTools final : public editor::EditorListener {
public:
  struct Host {
    WaylandConnection& wayland;
    ConfigService* config = nullptr;
    DesktopWidgetsHost& widgets;
    const desktop_widgets::WidgetLayout& layout;
    std::function<const desktop_edit::State&()> state;
    std::function<void(const desktop_edit::Event&)> dispatch;
    // The popover and the style panel.
    std::function<void()> closePanels;
    std::function<void()> refresh;
    std::function<void(std::optional<editor::Tab>)> tabShown;
    std::function<void()> done;
    std::function<void(std::optional<editor::Tab>)> showLockScreen;
    // The screen of the last press or key.
    std::function<std::string()> screen;
    // Puts a clock on that screen; false without room.
    std::function<bool()> addClock;
    std::function<void(const std::string&)> announce;
  };

  explicit DesktopTools(Host host);
  ~DesktopTools() override;

  // As edit mode starts.
  void begin(std::optional<editor::Tab> tab);
  [[nodiscard]] std::optional<editor::Tab> tab() const noexcept { return m_tab; }
  [[nodiscard]] editor::EditorTools tools(const std::string& screen);
  // The clock that the tools set: the selected one, else the first of this screen, else any.
  [[nodiscard]] const GridWidgetState* clock(const std::string& screen) const;
  // Whether the Clock tab holds all settings of this widget.
  [[nodiscard]] static bool sets(const GridWidgetState& widget);
  [[nodiscard]] desktop_edit::Pictures shownPictures() const;
  // For the session's HangPictures.
  void hang(const desktop_edit::Pictures& pictures);

  void showSide(editor::Side side) override;
  void undoStep() override;
  void redoStep() override;
  void finishEditing() override;
  void showTab(std::optional<editor::Tab> tab) override;
  void pickPicture(std::size_t index) override;
  void addPicture() override;
  void choosePictureFolder() override;
  void filterPictures(std::size_t filter) override;
  void switchPictureScope() override;
  void setBlur(float) override {}
  void setDim(float) override {}
  void pickLook(std::size_t index) override;
  void pressLookChip(std::size_t index) override;
  void pickFont(std::size_t index, bool all) override;
  void showAllFonts(bool) override {}
  void setClockSlider(editor::ClockSlider slider, float value) override;
  void setClockShape(float weight, float width) override;
  void pressClockToggle(std::size_t index) override;
  void pickMaterial(std::size_t index) override;
  void pickColour(std::size_t index) override;
  void chooseColour() override;
  void pickWidget(std::size_t) override {}
  void pressWidgetChip(std::size_t) override {}
  void settled() override;

private:
  using Settings = desktop_clock::SettingsMap;

  [[nodiscard]] editor::PictureTools pictureTools(const std::string& screen) const;
  [[nodiscard]] editor::LookTools lookTools(const std::string& screen) const;
  [[nodiscard]] editor::ClockTools clockTools(const std::string& screen) const;
  [[nodiscard]] std::vector<editor::ClockLook> shownLooks() const;
  [[nodiscard]] std::string connector(const std::string& screen) const;
  [[nodiscard]] std::string pictureOf(const std::string& screen) const;
  [[nodiscard]] std::string pictureFolder() const;
  // The lock screen's own picture, where the desktop can show it.
  [[nodiscard]] std::string lockPicture() const;
  void hangOn(const std::string& picture);
  // Makes the clock's settings what `change` makes of them, a clock where there is none, no larger than its room.
  void dress(const std::function<void(Settings&)>& change, const std::string& run = {});

  Host m_host;
  editor::PictureShelf m_shelf;
  std::optional<editor::Tab> m_tab;
  bool m_allDisplays = true;
  std::shared_ptr<char> m_alive = std::make_shared<char>();
};
