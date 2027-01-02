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

  // The content's area with this tab focus key takes the keyboard when the popover opens and when its content is built
  // again.
  static constexpr const char* kFocusKey = "popover";

  struct KeyHandler {
    virtual ~KeyHandler() = default;
    virtual bool handlePopoverKey(const KeyboardEvent& event) = 0;
    // What takes the keys as the popover opens.
    [[nodiscard]] virtual InputArea* popoverFocus() { return nullptr; }
  };

  // Content that stays while the card goes to another size (Content::Kept): it lays itself out at every size on the way.
  struct Follower {
    virtual ~Follower() = default;
    // The card sets out for another size, from where it is now.
    virtual void cardLeaves() = 0;
    // How much of that way is behind it, 0 to 1; told before each layout.
    virtual void cardAt(float way) = 0;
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
  // What a resize brings: the same content at another size (a list grew), other content (another page), or what is there
  // already, as it changed itself (a Follower): its controls keep their own motion, and nothing is built again.
  enum class Content : std::uint8_t { Same, Replaced, Kept };
  // The anchor moved or the content changed size: the open popover follows, keeping its grab, and builds its content
  // again once, unless it is Kept. A new size Morphs the card; Replaced content also crosses the faces (rulebook 7.4).
  void resize(std::int32_t anchorX, std::int32_t anchorY, std::int32_t anchorWidth, std::int32_t anchorHeight,
              float width, float height, Content content = Content::Same);
  void setOnClosed(std::function<void()> closed) { m_closed = std::move(closed); }

  using DialogPopupHost::isOpen;
  using DialogPopupHost::onKeyboardEvent;
  using DialogPopupHost::onPointerEvent;
  using DialogPopupHost::surface;

protected:
  void populateContent(Node* contentParent, std::uint32_t width, std::uint32_t height) override;
  void layoutSheet(float contentWidth, float contentHeight) override;
  void cancelToFacade() override {}
  [[nodiscard]] InputArea* initialFocusArea() override;
  [[nodiscard]] float computePadding(float /*scale*/) const override { return 0.0F; }
  void onSheetClose() override;
  void onClosed() override;
  [[nodiscard]] popup_return::Motion returnMotion() const override;
  [[nodiscard]] std::optional<popup_chrome::CardShape> returnGlass() const override;
  bool preDispatchKeyboard(const KeyboardEvent& event) override;
  void buildCard(Node& root) override;
  [[nodiscard]] popup_motion::Rect cardRect() const override;
  [[nodiscard]] bool rebuildsOnResize() const override { return false; }

private:
  [[nodiscard]] PopupSurfaceConfig popupConfig() const;
  [[nodiscard]] PopupSurfaceConfig popupConfig(float width, float height) const;
  // The card corner that stays put while the card changes size, after any flip by the compositor: Grow starts there
  // (rulebook P10).
  struct Corner {
    bool right = true;
    bool bottom = false;
  };
  [[nodiscard]] Corner fixedCorner() const;
  [[nodiscard]] std::pair<float, float> fixedPoint(const popup_motion::Rect& card) const;
  // Morph (rulebook 7.3, 7.4): the card springs to the new size; Replaced content also crosses the faces, the new
  // one coming in from half the travel.
  void morphTo(float width, float height, Content content);
  void crossFaces();
  void focusContent();
  void onMorphStep();
  [[nodiscard]] float morphTravel() const; // the part of the way the card has covered on the axis that moves most
  void settleMorph();
  void startIncoming();
  void dropOutgoing();
  void applyOpenTransform();
  void clearMotion();

  popup_chrome::CardGlass m_cardGlass;
  // The card size while it morphs; the surface holds both sizes until it settles.
  float m_cardWidth = 0.0F;
  float m_cardHeight = 0.0F;
  float m_fromWidth = 0.0F;
  float m_fromHeight = 0.0F;
  bool m_morphing = false;
  bool m_kept = false; // what the card shows lays itself out at the size it has now
  bool m_incomingStarted = false;
  AnimationManager::Id m_widthAnim = 0;
  AnimationManager::Id m_heightAnim = 0;
  AnimationManager::Id m_outgoingAnim = 0;
  AnimationManager::Id m_incomingAnim = 0;
  Node* m_outgoing = nullptr;
  float m_outgoingWidth = 0.0F;
  float m_outgoingHeight = 0.0F;
  popup_motion::Rect m_glassRect{};
  float m_openScale = 1.0F;
  float m_openOpacity = 1.0F;
  AnimationManager::Id m_openScaleAnim = 0;
  AnimationManager::Id m_openOpacityAnim = 0;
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
