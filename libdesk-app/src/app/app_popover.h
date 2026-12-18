#pragma once

#include "ui/dialogs/dialog_popup_host.h"
#include "ui/ui_settings.h"

#include <functional>
#include <memory>

class Node;

// A popover under a header control (FILES-UI-SPEC §14 jobs popover), or beside a sidebar card: an xdg_popup in the
// menu material with any content. Outside clicks and Escape close it.
class AppPopover final : public DialogPopupHost {
public:
  // Below: under the anchor, right edges lined up. Beside: right of the anchor, bottom edges lined up. Above: 8 over
  // the anchor, right edges lined up; it grows upward, so a resize keeps its bottom (§9.9 popover offset).
  enum class Side : std::uint8_t { Below, Beside, Above };

  struct KeyHandler {
    virtual ~KeyHandler() = default;
    virtual bool handlePopoverKey(const KeyboardEvent& event) = 0;
  };

  struct Request {
    Surface* parent = nullptr;
    std::uint32_t serial = 0;
    // The control the popover hangs under, in window surface coordinates.
    std::int32_t anchorX = 0;
    std::int32_t anchorY = 0;
    std::int32_t anchorWidth = 1;
    std::int32_t anchorHeight = 1;
    float width = 0.0F; // physical-size content box, already scaled
    float height = 0.0F;
    float scale = 1.0F;
    std::function<std::unique_ptr<Node>(float scale)> content;
    Side side = Side::Below;
  };

  AppPopover(Display& display, RenderContext& renderContext);
  ~AppPopover() override;

  void open(Request request);
  void close() { destroyPopup(); }
  // Builds the content again (the jobs list changed); keeps the popover open.
  void refresh();
  // The anchor moved or the content changed size: the open popover follows, keeping its grab, and builds its content
  // again once.
  void resize(std::int32_t anchorX, std::int32_t anchorY, std::int32_t anchorWidth, std::int32_t anchorHeight,
              float width, float height);
  void setOnClosed(std::function<void()> closed) { m_closed = std::move(closed); }

  using DialogPopupHost::isOpen;
  using DialogPopupHost::onKeyboardEvent;
  using DialogPopupHost::onPointerEvent;
  using DialogPopupHost::surface;

protected:
  void populateContent(Node* contentParent, std::uint32_t width, std::uint32_t height) override;
  void layoutSheet(float contentWidth, float contentHeight) override;
  void cancelToFacade() override {}
  [[nodiscard]] InputArea* initialFocusArea() override { return nullptr; }
  [[nodiscard]] float computePadding(float /*scale*/) const override { return 0.0F; }
  // The card's right edge lines up with the control's; above it, the card's bottom (not its shadow's) keeps the gap.
  [[nodiscard]] popup_chrome::Attachment chromeAttachment() const override {
    return {.horizontal = popup_chrome::HorizontalAttachment::Right,
            .vertical = m_request.side == Side::Above ? popup_chrome::VerticalAttachment::Bottom
                                                      : popup_chrome::VerticalAttachment::Center};
  }
  void onSheetClose() override;
  bool preDispatchKeyboard(const KeyboardEvent& event) override;

private:
  [[nodiscard]] PopupSurfaceConfig popupConfig() const;
  class Settings final : public UiSettings {
  public:
    float scale = 1.0F;
    [[nodiscard]] float uiScale() const override { return scale; }
    [[nodiscard]] ShadowStyle shadowStyle() const override { return {}; }
  };

  Settings m_settings;
  Request m_request;
  Node* m_parent = nullptr;
  Node* m_body = nullptr;
  std::function<void()> m_closed;
};
