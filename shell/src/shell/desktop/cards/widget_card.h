#pragma once

#include "core/timer_manager.h"
#include "shell/desktop/cards/card_glass.h"
#include "shell/desktop/cards/card_model.h"
#include "shell/desktop/cards/card_paint.h"
#include "shell/desktop/desktop_widget.h"
#include "widgets/widget_grid.h"
#include "ui/controls/focus_ring.h"
#include "core/signal.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Box;
class Glyph;
class Image;
class InputArea;
class Label;
class Node;
class Renderer;

namespace desktop_cards {

  // The text styles of the cards' mockup.
  enum class CardText : std::uint8_t {
    Footnote, // the place, the second lines
    Body,     // the condition, day names
    Caption,  // times, hours, degrees on the curve; figures of one width
    Hero,     // the large temperature
    Title,    // a notice or quiet title
    Button,   // on a capsule
    Track,    // the small music card's title
    TrackMedium,
    TrackLarge,
    Lead, // the event or state a day card leads with
    Timer,      // the Focus card's time
    TimerHours, // the same with an hour before it
  };

  // A desktop widget of the new set: it draws at exactly its grid box, one mockup unit per logical px at ui scale 1,
  // on module glass. It redraws only when what it shows changes and keeps no timer while it is not shown.
  class WidgetCard : public DesktopWidget {
  public:
    ~WidgetCard() override;

    void create() final;
    void layout(Renderer& renderer) final;
    void setShown(bool shown) final;
    // The picture behind the card (`screen`, over an sw x sh output) and the card's box on it. Call after layout(),
    // once the glass is set.
    void setBackdrop(
        Renderer& renderer, const LumaGrid& screen, float sw, float sh, const desktop_widgets::WidgetBox& box
    );

    [[nodiscard]] desktop_widgets::WidgetSize size() const noexcept { return m_size; }
    // From card_samples.
    void showSample() noexcept final { m_sample = true; }
    // On a lock screen a press opens no app, panel or dialog and changes no file: the card as a whole and a notice have
    // no button, and of a card's own only those with LockedPress::Works stay. Before create().
    void useOnLock() noexcept { m_onLock = true; }

  protected:
    explicit WidgetCard(desktop_widgets::WidgetSize size);
    [[nodiscard]] bool sampled() const noexcept { return m_sample; }
    [[nodiscard]] bool onLock() const noexcept { return m_onLock; }

    // Creates the card's nodes under `content`, once.
    virtual void build(Node& content) = 0;
    // Recomputes what the card shows; true when that differs from before.
    virtual bool sync() = 0;
    // Puts what sync() computed onto the nodes, at the current unit.
    virtual void present(Renderer& renderer) = 0;
    // When what the card shows next changes by the clock; empty when it does not.
    [[nodiscard]] virtual std::optional<std::chrono::milliseconds> nextChange() const { return std::nullopt; }
    // A newly painted ground went up, fading in over the one before it or there at once.
    virtual void groundShown(bool fading) { (void)fading; }
    // A background ground paint completed; `empty` is true when it produced no pixels.
    virtual void groundReady(bool empty) { (void)empty; }
    // Called when surface visibility changes.
    virtual void onShownChanged(bool shown) { (void)shown; }
    // The card's corner in logical px, at the current unit and corner setting.
    [[nodiscard]] virtual float cornerRadius() const;
    // Inset and corner radius of the painted ground raster inside the card box.
    [[nodiscard]] virtual float groundInset() const { return kGroundInset; }
    [[nodiscard]] virtual float groundRadius() const;
    [[nodiscard]] bool isShown() const noexcept { return m_shown; }
    void setGlassEnabled(bool enabled);

    // `units` of the mockup in logical px.
    [[nodiscard]] float px(float units) const noexcept { return units * m_unit; }
    [[nodiscard]] float radiusScale() const noexcept;

    Label* addText(Node& parent);
    // Sets one line of text in `style` with its line box's left edge at (x, y) units, ellipsized at `maxWidth` units.
    // An empty text hides the label.
    void text(
        Label& label, Renderer& renderer, CardText style, std::string_view value, float x, float y, float maxWidth,
        float ink = kInk
    );
    // The same, with its right edge at `right`.
    void textRight(
        Label& label, Renderer& renderer, CardText style, std::string_view value, float right, float y, float maxWidth,
        float ink = kInk
    );
    // The same, centred on `centre`.
    void textCentred(
        Label& label, Renderer& renderer, CardText style, std::string_view value, float centre, float y, float maxWidth,
        float ink = kInk
    );

    // A capsule button with a keyboard focus ring. `name` is read by the screen reader.
    class Button;
    // Whether anyone near a locked computer may press the button; one they may not press is never shown there.
    enum class LockedPress : std::uint8_t { Off, Works };
    [[nodiscard]] std::unique_ptr<Button>
    makeButton(Node& parent, std::function<void()> onClick, LockedPress locked = LockedPress::Off);

    // The whole card as a button; other buttons lie over it. `onScroll` takes the wheel, in detents, down positive. A
    // right click opens the widget's menu (menuAction adds to it).
    void setCardAction(
        std::string name, std::function<void()> onClick, std::function<void(float)> onScroll = {}
    );

    // A symbol as an outline (the cards' mockup), where our own drawing of the name is solid.
    static void setOutlineGlyph(Glyph& glyph, std::string_view name);

    // The empty card: symbol, title, one line and a button. Hidden by showNotice with an empty title.
    void showNotice(Renderer& renderer, const CardNotice& notice, std::function<void()> onClick);

    // Paints the ground off the main thread and fades it in over the one before. An empty painter removes it.
    using Painter = std::function<Raster(float pixelsPerUnit)>;
    void setGround(Painter painter);
    // The ground as it is drawn now, with the one it fades in over.
    [[nodiscard]] std::vector<Image*> groundImages() const;

    // Hides the whole card, glass included.
    void setCardVisible(bool visible);

    // The inks of the card's own text on bare glass. The glass is darkened just as far as they, or a notice's inks,
    // need for 4.5:1 over what lies behind the card.
    void setGlassInks(std::vector<CardInk> inks);
    // The white of such a text that would be `preferred`, raised as far as this place needs.
    [[nodiscard]] float glassInk(float preferred) const;

    void doLayout(Renderer& renderer) final;
    void doUpdate(Renderer& renderer) final;
    void doRebindRenderer(Renderer& renderer) final;

  private:
    struct Notice;

    void measureUnit(Renderer& renderer);
    void refresh(Renderer& renderer);
    void schedule();
    void paintGround();
    void showRaster(Renderer& renderer);
    void dropPrevious(Renderer& renderer);
    void dropGround(Renderer& renderer);
    void applyDim();
    void setDim(float alpha);

    desktop_widgets::WidgetSize m_size;
    float m_unit = 1.0F;
    float m_radiusScale = 1.0F;
    float m_pixelsPerUnit = 0.0F;
    // Text grows with the text size setting up to L: the grid box does not grow with it.
    float m_textFit = 1.0F;
    bool m_shown = true;
    bool m_sample = false;
    bool m_onLock = false;
    Timer m_timer;
    Renderer* m_renderer = nullptr;

    Node* m_content = nullptr;
    Node* m_ground = nullptr;
    Node* m_body = nullptr;
    Box* m_dim = nullptr;
    std::vector<CardInk> m_glassInks;
    std::vector<CardInk> m_noticeInks;
    std::optional<Color> m_backdrop;
    // A backdrop was given since the card was last shown: what changes from now on fades.
    bool m_placed = false;
    float m_dimShown = 0.0F;
    float m_dimTarget = 0.0F;
    std::uint32_t m_dimFade = 0;
    Signal<>::ScopedConnection m_glassChanged;
    Image* m_image = nullptr;
    Image* m_previous = nullptr;
    std::uint32_t m_fade = 0;
    std::unique_ptr<Button> m_cardButton;
    std::unique_ptr<Notice> m_notice;

    Painter m_painter;
    std::shared_ptr<const Raster> m_raster;
    float m_rasterPixelsPerUnit = 0.0F;
    bool m_painting = false;
    bool m_rasterShown = false;
    std::uint64_t m_request = 0;
    std::shared_ptr<void> m_alive = std::make_shared<int>(0);
  };

  class WidgetCard::Button {
  public:
    // Places the button at (x, y) of `width` x `height` units, its corner `radius` units.
    void place(float unit, float x, float y, float width, float height, float radius);
    void setName(std::string name);
    void setEnabled(bool enabled);
    void setVisible(bool visible);
    // The fill of the capsule, a white of this strength; 0 draws none until the pointer is over it.
    void setFill(float alpha);
    [[nodiscard]] Node* node() const noexcept;

  private:
    friend class WidgetCard;
    void applyFill();
    void syncRing();
    void setOnClick(std::function<void()> onClick);

    Node* m_node = nullptr;
    Box* m_fill = nullptr;
    InputArea* m_area = nullptr;
    FocusRing m_ring;
    float m_alpha = 0.0F;
    // How far inside the button its focus ring's shape sits.
    float m_ringInset = 0.0F;
    bool m_hoverShown = true;
    bool m_allowed = true;
    float m_width = 0.0F;
    float m_height = 0.0F;
    float m_radius = 0.0F;
  };

} // namespace desktop_cards
