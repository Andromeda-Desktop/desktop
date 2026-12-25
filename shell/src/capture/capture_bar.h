#pragma once

#include "capture/capture_selection.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class Button;
class Flex;
class Node;
class Renderer;
struct GlassCard;
struct wl_output;

namespace capture {

  struct FolderChoice {
    std::string label;
    // As the setting keeps it; empty for the default folder.
    std::string path;
    bool operator==(const FolderChoice&) const = default;
  };

  // What Options shows and changes. Each value belongs to a setting of [shell.screenshot].
  struct BarSettings {
    std::uint8_t timer = 0;
    bool pointer = false;
    bool copy = true;
    // Copying is where the picture goes, with no other place for it.
    bool copyFixed = false;
    bool sameArea = false;
    std::string directory;
    std::vector<FolderChoice> folders;
    bool operator==(const BarSettings&) const = default;
  };

  inline constexpr std::uint8_t kTimerSeconds[] = {0, 3, 5, 10};

  // How much of a screen's height, from its lower end, the shell's own dock and bars take; in logical pixels.
  using BottomTaken = std::function<float(wl_output*)>;

  // How far the lower edges of the bar and the countdown stand from the lower end of a screen.
  [[nodiscard]] float barBottom(float taken, float uiScale);

  // From the lower end of a screen to above the tallest page of the bar's menu.
  [[nodiscard]] float barReach(const BarSettings& settings, float bottom, float uiScale);

  struct BarRect {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
  };

  // The capture bar of one screen: the mode buttons, Options with its menu, and Capture.
  class CaptureBar {
  public:
    // Each runs after the input event that asked for it, so it may destroy the bar.
    struct Actions {
      std::function<void(capture_selection::Mode)> choose;
      std::function<void()> capture;
      std::function<void(const BarSettings&)> change;
      std::function<void()> allScreens;
      std::function<void()> otherFolder;
      // The bar or its menu needs a new layout.
      std::function<void()> relayout;
    };
    struct View {
      capture_selection::Mode mode = capture_selection::Mode::Area;
      bool canCapture = false;
      bool allScreensChosen = false;
      bool severalScreens = false;
      // The still knows the windows.
      bool windows = false;
      // The text of the held screens can be read.
      bool text = false;
      BarSettings settings;
    };

    explicit CaptureBar(Actions actions);
    ~CaptureBar();
    CaptureBar(const CaptureBar&) = delete;
    CaptureBar& operator=(const CaptureBar&) = delete;

    // The nodes go into `parent`, which outlives the bar.
    void attach(Node& parent, float uiScale);
    // Before that parent is destroyed, when another one will follow.
    void detach();
    void setView(const View& view);
    // Centred, `bottom` above the lower edge of a surface of this size; labels go and then everything shrinks when it
    // is too narrow.
    void layout(Renderer& renderer, float width, float height, float bottom);
    void setVisible(bool visible);

    [[nodiscard]] BarRect barRect() const;
    [[nodiscard]] BarRect menuRect() const;
    [[nodiscard]] bool menuOpen() const noexcept { return m_page != Page::Closed; }
    void closeMenu();
    // One step out of the menu; false when it is closed.
    bool back();
    // The bar's nodes or the open menu's, for Tab.
    [[nodiscard]] Node* focusRoot() const noexcept;
    [[nodiscard]] Node* bar() const noexcept;
    // The glass under the bar and its menu. Each card's inkRoot is the Flex that it lies under.
    void glass(std::vector<GlassCard>& cards) const;

  private:
    enum class Page : std::uint8_t { Closed, Main, Timer, Folder };

    void buildBar();
    void buildMenu();
    // Text is copied when the frame is drawn: nothing is saved, so those buttons are away.
    void showSaving();
    void open(Page page);
    void act(std::function<void()> action);

    Actions m_actions;
    Node* m_parent = nullptr;
    Flex* m_bar = nullptr;
    Flex* m_menu = nullptr;
    Button* m_options = nullptr;
    // From the last separator of the bar to its end.
    std::vector<Node*> m_saving;
    Page m_page = Page::Closed;
    View m_view;
    float m_uiScale = 1.0F;
    // The scale and labels that fit the surface.
    float m_fit = 1.0F;
    bool m_labels = true;
    float m_surfaceWidth = 0.0F;
    bool m_barStale = true;
    bool m_menuStale = false;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace capture
