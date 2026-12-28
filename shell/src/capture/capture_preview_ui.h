#pragma once

#include "capture/capture_preview.h"
#include "compositors/screencopy_capture.h"
#include "core/latest_request.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "wayland/glass_surface.h"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Box;
class Button;
class CompositorPlatform;
class ConfigService;
class DragIconSurface;
class Flex;
class Glyph;
class Image;
class InputArea;
class Label;
class LayerSurface;
class Node;
class RenderContext;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;
struct wl_output;
struct wl_surface;

namespace capture {

  struct CornerTaken {
    float bottom = 0.0F;
    float right = 0.0F;
  };
  using CornerTakenProbe = std::function<CornerTaken(wl_output*)>;

  // Presents the screenshot preview stack (bottom-right corner) and pinned pictures over windows.
  // Drives capture_preview::transition() and routes clipboard, mark-up and errors back through its owner.
  class CapturePreviewUi {
  public:
    struct PictureSource {
      std::optional<std::filesystem::path> path;
      std::shared_ptr<const std::vector<std::uint8_t>> png;
      std::shared_ptr<const ScreencopyImage> full;
    };
    struct Actions {
      std::function<void(PictureSource)> copy;
      std::function<void(PictureSource)> edit;
      std::function<void(std::string)> notifyError;
    };

    CapturePreviewUi(
        WaylandConnection& wayland, CompositorPlatform& platform, ConfigService& config, Actions actions
    );
    ~CapturePreviewUi();
    CapturePreviewUi(const CapturePreviewUi&) = delete;
    CapturePreviewUi& operator=(const CapturePreviewUi&) = delete;

    void setRenderContext(RenderContext* renderContext) { m_renderContext = renderContext; }
    void setCornerTakenProbe(CornerTakenProbe probe) { m_cornerTaken = std::move(probe); }

    void added(
        capture_preview::CardId id, std::shared_ptr<const ScreencopyImage> image, double scale, bool copyPending,
        bool filePending, std::optional<std::string> copyError, std::string folderHint
    );
    void encoded(
        capture_preview::CardId id, bool copied, std::shared_ptr<const std::vector<std::uint8_t>> png
    );
    void saved(capture_preview::CardId id, const std::filesystem::path& path);
    void failed(capture_preview::CardId id, capture_preview::FailLeg leg, const std::string& reason);

    // Keeps the preview card and the pins' buttons out of the next picture: both turn transparent in a commit that
    // goes ahead of the request for the still.
    void hideForStill();
    void showAfterStill();

    void onSessionLocked();
    void onOutputChange();
    void shutdown();

    [[nodiscard]] bool onPointerEvent(const PointerEvent& event);
    [[nodiscard]] bool onKeyboardEvent(const KeyboardEvent& event);
    [[nodiscard]] bool ownsSurface(const wl_surface* surface) const noexcept;
    // The room the preview takes in the lower right corner, from the output's edges, with its stack at its tallest;
    // nothing on an output without one.
    [[nodiscard]] CornerTaken cornerReach(const wl_output* output) const noexcept;
    [[nodiscard]] bool hasCards() const noexcept { return !m_state.cards.empty(); }
    [[nodiscard]] bool hasPins() const noexcept { return !m_state.pins.empty(); }
    [[nodiscard]] const capture_preview::State& state() const noexcept { return m_state; }

  private:
    struct ScaledImage {
      std::vector<std::uint8_t> rgba;
      int width = 0;
      int height = 0;
      bool operator==(const ScaledImage&) const = default;
    };
    struct CardData {
      capture_preview::CardId id = 0;
      std::string folder;
      std::filesystem::path path;
      std::shared_ptr<const std::vector<std::uint8_t>> png;
      ScaledImage thumb;
      bool thumbReady = false;
      bool thumbDirty = false;
      bool thumbRequested = false;
    };
    struct PinView;

    using PngReply = std::function<void(const std::string&)>;

    [[nodiscard]] static capture_preview::TimeMs nowMs() noexcept;
    [[nodiscard]] float uiScale() const noexcept;
    [[nodiscard]] bool reducedMotion() const noexcept;
    [[nodiscard]] wl_output* outputForName(const std::string& name) const noexcept;
    [[nodiscard]] wl_output* preferredOutput() const noexcept;
    [[nodiscard]] std::string focusedScreenName() const;
    [[nodiscard]] capture_preview::Size screenSizeOf(const std::string& name) const noexcept;

    // An event that arrives while an effect is carried out waits its turn, after the effects of the one before.
    void feed(const capture_preview::Event& event);
    void runEffect(const capture_preview::Effect& effect);
    void updatePinSources(capture_preview::CardId card);
    // A card surface that goes while cards remain takes its pointer, focus and closing fade with it.
    void releaseCardHolds();
    void onKeyboardFocus(wl_surface* surface, bool entered);
    void scheduleThumbnail(capture_preview::CardId id, std::shared_ptr<const ScreencopyImage> image, wl_output* output);
    void answerPngWaiters(capture_preview::CardId id, const std::string& bytes);
    void resolvePngLater(capture_preview::CardId id, PngReply reply);

    void ensureCardSurface();
    void destroyCardSurface();
    void updateCardMargins();
    void prepareCardFrame();
    void buildCardScene(float width, float height);
    void updateCardContent(float width, float height);
    void beginCardClose();
    void endCardClose();
    void startCardDrag(capture_preview::CardId id);
    [[nodiscard]] PictureSource cardSource(capture_preview::CardId id);
    void copyCard(capture_preview::CardId id);
    void editCard(capture_preview::CardId id);
    void pinCard(capture_preview::CardId id);

    void showPin(capture_preview::PinId id);
    void syncPin(PinView& view, const capture_preview::Pin& pin);
    void destroyPinView(PinView& view);
    void destroyPinBar(PinView& view);
    void ensurePinBar(PinView& view, const capture_preview::Pin& pin);
    void preparePinImage(PinView& view);
    void preparePinBar(PinView& view);
    void requestPinTexture(capture_preview::PinId id, int width, int height, double scale);
    void positionPinBar(PinView& view, const capture_preview::Pin& pin);
    void updatePinBarInput(PinView& view, const capture_preview::Pin& pin);
    void dragPin(PinView& view, const capture_preview::Pin& pin, double sx, double sy);
    void dropPin(PinView& view, double sx, double sy);
    void schedulePinHoverLeave(capture_preview::PinId id);
    [[nodiscard]] PinView* pinViewOf(const wl_surface* surface) const noexcept;
    [[nodiscard]] PictureSource pinSource(const PinView& view) const;
    void copyPin(capture_preview::PinId id);
    void editPin(capture_preview::PinId id);

    WaylandConnection& m_wayland;
    CompositorPlatform& m_platform;
    ConfigService& m_config;
    RenderContext* m_renderContext = nullptr;
    Actions m_actions;
    CornerTakenProbe m_cornerTaken;

    capture_preview::State m_state;
    std::map<capture_preview::CardId, CardData> m_cardData;
    // At most one uncompressed full picture is kept across all live cards.
    std::optional<std::pair<capture_preview::CardId, std::shared_ptr<const ScreencopyImage>>> m_fullPicture;
    // Held separately from m_cardData so a drop that closes its card still answers an in-flight image/png send.
    std::map<capture_preview::CardId, std::vector<PngReply>> m_waitingPngReplies;
    Timer m_deadlineTimer;

    bool m_hiddenForStill = false;
    bool m_feeding = false;
    std::deque<capture_preview::Event> m_events;
    wl_surface* m_focusedSurface = nullptr;

    // Preview card surface state (destroyed scene-before-animations-before-surface).
    std::unique_ptr<LayerSurface> m_cardSurface;
    wl_output* m_cardOutput = nullptr;
    GlassSurface m_cardGlass;
    GlassInk m_cardInk;
    AnimationManager m_cardAnimations;
    InputDispatcher m_cardInput;
    std::unique_ptr<Node> m_cardRoot;
    std::vector<Box*> m_backTabs;
    Flex* m_card = nullptr;
    Box* m_pictureWell = nullptr;
    Image* m_picture = nullptr;
    InputArea* m_pictureArea = nullptr;
    Flex* m_statusRow = nullptr;
    Glyph* m_statusGlyph = nullptr;
    Label* m_statusPrimary = nullptr;
    Label* m_statusSecondary = nullptr;
    Flex* m_actionsRow = nullptr;
    Button* m_copyButton = nullptr;
    Button* m_editButton = nullptr;
    Button* m_pinButton = nullptr;
    Button* m_closeButton = nullptr;
    std::size_t m_builtBehind = 0;
    float m_builtScale = 0.0F;
    float m_builtCornerScale = -1.0F;
    bool m_cardAnimateOpen = false;
    // The surface's whole opacity is down and has to be raised again.
    bool m_cardFaded = false;
    // A closed event speaks for the card surface it was set on only.
    LatestRequest m_cardSurfaceRequest;
    capture_preview::CardId m_shownFrontId = 0;
    bool m_cardPointerInside = false;
    bool m_cardPressed = false;
    double m_pressX = 0.0;
    double m_pressY = 0.0;
    std::uint32_t m_pressSerial = 0;
    capture_preview::CardId m_pressedCardId = 0;
    std::unique_ptr<DragIconSurface> m_dragIcon;
    std::unique_ptr<Node> m_dragIconRoot;

    // Pinned pictures.
    capture_preview::PinId m_nextPinId = 1;
    std::map<capture_preview::PinId, std::unique_ptr<PinView>> m_pins;

    Signal<wl_surface*, bool>::ScopedConnection m_focusConn;
    Signal<>::ScopedConnection m_glassConn;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace capture
