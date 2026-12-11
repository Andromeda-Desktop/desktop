#include "shell/settings/biometric_enroll_sheet.h"

#include "auth/biometric_enrollment.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "platform/surface.h"
#include "render/core/renderer.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/countdown_ring.h"
#include "ui/controls/fingerprint.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/popup_chrome.h"
#include "ui/style.h"
#include "wayland/glass_surface.h"

#include <algorithm>
#include <utility>

namespace settings {

  namespace {

    // The drawn print fills 90 % of it; the rest is room for the success glow.
    constexpr float kFingerprintSize = 144.0F;
    constexpr float kFaceCircle = 128.0F;
    constexpr float kFaceGlyph = 52.0F;
    // The sheet's card, as wide as an alert: the print, a headline, two lines of prompt and the buttons.
    constexpr const float& kSheetWidth = Tokens::componentDialogAlertWidth;
    constexpr float kSheetHeight = 336.0F;
    constexpr int kPromptLines = 2;

  } // namespace

  BiometricEnrollSheet::~BiometricEnrollSheet() { destroyPopup(); }

  void BiometricEnrollSheet::initialize(Display& display, const UiSettings& settings, RenderContext& renderContext) {
    initializeBase(display, settings, renderContext);
  }

  void BiometricEnrollSheet::open(BiometricEnrollSheetRequest request) {
    if (request.parent.surface == nullptr) {
      return;
    }
    if (isOpen()) {
      close();
    }
    m_request = std::move(request);
    m_request.scale = std::max(0.1F, m_request.scale);
    m_phase = Phase::Running;
    m_progress = 0.0F;
    m_rejections = 0;
    m_prompt = i18n::tr(m_request.face ? "setup-wizard.face-turn" : "setup-wizard.finger-place");
    m_failure.clear();
    clearNodePointers();

    const float scale = m_request.scale;
    const auto width = static_cast<std::uint32_t>(std::max(1.0F, kSheetWidth * scale));
    const auto height = static_cast<std::uint32_t>(std::max(1.0F, kSheetHeight * scale));
    const PopupParent& parent = m_request.parent;
    const PopupSurfaceConfig config{
        .anchorX = static_cast<std::int32_t>(parent.width / 2),
        .anchorY = static_cast<std::int32_t>(parent.height / 2),
        .anchorWidth = 1,
        .anchorHeight = 1,
        .width = width,
        .height = height,
        .anchor = PopupAnchor::None,
        .gravity = PopupGravity::None,
        .constraintAdjustment = PopupConstraint::SlideX | PopupConstraint::SlideY,
        .serial = parent.serial,
        // A sheet: a click outside does not dismiss it; Cancel and Escape do.
        .grab = false,
    };
    if (!openPopupAsChild(config, parent)) {
      m_request = {};
    }
  }

  void BiometricEnrollSheet::close() { destroyPopup(); }

  void BiometricEnrollSheet::sync(const BiometricEnrollment& enroll) {
    if (!isOpen() || m_phase != Phase::Running) {
      return;
    }
    if (!enroll.prompt().empty() && enroll.prompt() != m_prompt) {
      m_prompt = enroll.prompt();
      if (m_promptLabel != nullptr) {
        m_promptLabel->setText(m_prompt);
      }
    }
    if (enroll.rejections() > m_rejections) {
      m_rejections = enroll.rejections();
      if (m_fingerprint != nullptr) {
        m_fingerprint->reject();
      }
    }
    setProgress(enroll.progress());
    requestLayout();
  }

  void BiometricEnrollSheet::finished(bool ok, const std::string& failure) {
    if (!isOpen() || m_phase != Phase::Running) {
      return;
    }
    m_phase = ok ? Phase::Done : Phase::Failed;
    m_failure = failure;
    if (ok) {
      setProgress(1.0F);
      if (m_fingerprint != nullptr) {
        m_fingerprint->celebrate();
      }
    } else if (m_fingerprint != nullptr) {
      m_fingerprint->reject();
    }
    applyPhase(/*refocus=*/true);
  }

  void BiometricEnrollSheet::populateContent(Node* contentParent, std::uint32_t /*width*/, std::uint32_t /*height*/) {
    clearNodePointers();
    applyGlass();
    const float scale = m_request.scale;
    const float textWidth = (kSheetWidth - 2.0F * Tokens::componentDialogAlertPadding) * scale;

    auto root = ui::column({.out = &m_root, .align = FlexAlign::Center, .justify = FlexJustify::Center});

    if (m_request.face) {
      root->addChild(buildFaceVisual());
    } else {
      auto fingerprint = std::make_unique<Fingerprint>();
      fingerprint->setFingerprintSize(kFingerprintSize * scale);
      fingerprint->setProgress(m_progress);
      m_fingerprint = fingerprint.get();
      root->addChild(std::move(fingerprint));
    }

    root->addChild(ui::node({.height = Tokens::spaceP16 * scale}));
    root->addChild(ui::label({
        .out = &m_headline,
        .fontSize = Tokens::typeTitle3.size * scale,
        .fontWeight = FontWeight::SemiBold,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxWidth = textWidth,
        .maxLines = 2,
        .textAlign = TextAlign::Center,
    }));
    root->addChild(ui::node({.height = Tokens::spaceP8 * scale}));
    root->addChild(ui::label({
        .out = &m_promptLabel,
        .fontSize = Style::fontSizeBody * scale,
        .color = colorSpecFromRole(ColorRole::Label2),
        .maxWidth = textWidth,
        .maxLines = kPromptLines,
        .textAlign = TextAlign::Center,
    }));
    root->addChild(ui::node({.height = Tokens::spaceP20 * scale}));

    const float buttonHeight = Tokens::sizeControlM * scale;
    const auto button = [&](Button** out, const std::string& text, ButtonVariant variant,
                            std::function<void()> action) {
      return ui::button({
          .out = out,
          .text = text,
          .fontSize = Style::fontSizeBody * scale,
          .variant = variant,
          .minWidth = Tokens::componentDialogButtonMinWidth * scale,
          .minHeight = buttonHeight,
          .paddingV = 0.0F,
          .paddingH = Style::spaceMd * scale,
          .radius = buttonHeight * 0.5F,
          // Deferred: closing destroys the button whose click is still dispatching.
          .onClick = [this, action = std::move(action)] { deferWhileAlive(action); },
      });
    };
    auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .gap = Style::spaceSm * scale});
    buttons->addChild(
        button(&m_cancelButton, i18n::tr("common.actions.cancel"), ButtonVariant::Default, [this] { close(); })
    );
    buttons->addChild(
        button(&m_closeButton, i18n::tr("settings.privacy.enroll-close"), ButtonVariant::Default, [this] { close(); })
    );
    buttons->addChild(button(&m_retryButton, i18n::tr("settings.privacy.enroll-try-again"), ButtonVariant::Primary,
                             [this] { retry(); }));
    buttons->addChild(
        button(&m_doneButton, i18n::tr("settings.privacy.enroll-done"), ButtonVariant::Primary, [this] { close(); })
    );
    root->addChild(std::move(buttons));

    contentParent->addChild(std::move(root));
    // Not yet laid out: initialFocusArea takes the focus once the scene is built.
    applyPhase(/*refocus=*/false);
  }

  // The card as one compositor glass shape with the shell popover glass in the island tone, like the other shell
  // popup cards. When the compositor draws the tint, the card drops its own fill; without dsk shapes the surface
  // falls back to a blur region and the card keeps its glass-tinted fill.
  void BiometricEnrollSheet::applyGlass() {
    if (m_surface == nullptr || m_bgNode == nullptr || m_sceneRoot == nullptr) {
      return;
    }
    const float radius = Style::scaledRadius(Tokens::componentDialogRadius);
    m_glassConn = bindIslandTone(m_sceneRoot);
    m_bgNode->setGlassFill(glass::Kind::Shape);
    m_bgNode->setBorder(colorSpecFromRole(ColorRole::Stroke), Style::borderWidth);
    m_bgNode->setRadius(radius);
    const bool compositorTint = m_surface->setGlassCard(GlassCard{
        .rect = GlassRect{
            .x = m_chrome.contentX(),
            .y = m_chrome.contentY(),
            .width = m_chrome.contentWidth,
            .height = m_chrome.contentHeight,
        },
        .radius = radius,
        .material = Style::popoverMaterial(),
        .node = m_sceneRoot.get(),
        .onDensity = popup_chrome::inkLiftOnDensity(*m_sceneRoot),
    });
    if (compositorTint) {
      m_bgNode->setFill(clearColorSpec());
    }
  }

  std::unique_ptr<Node> BiometricEnrollSheet::buildFaceVisual() {
    const float scale = m_request.scale;
    const float size = kFaceCircle * scale;
    auto circle = ui::column({
        .align = FlexAlign::Center,
        .justify = FlexJustify::Center,
        .fill = colorSpecFromRole(ColorRole::Fill1),
        .radius = size * 0.5F,
        .width = size,
        .height = size,
    });
    auto ring = std::make_unique<CountdownRing>();
    ring->setRingSize(size);
    ring->setThickness(Style::spaceXs * scale);
    ring->setProgress(m_progress);
    ring->setParticipatesInLayout(false);
    m_ring = static_cast<CountdownRing*>(circle->addChild(std::move(ring)));
    circle->addChild(ui::glyph({
        .glyph = "face-id",
        .glyphSize = kFaceGlyph * scale,
        .color = colorSpecFromRole(ColorRole::Label2),
    }));
    return circle;
  }

  void BiometricEnrollSheet::layoutSheet(float contentWidth, float contentHeight) {
    if (m_root == nullptr || renderContext() == nullptr) {
      return;
    }
    m_root->setSize(contentWidth, contentHeight);
    m_root->layout(renderer());
  }

  InputArea* BiometricEnrollSheet::initialFocusArea() {
    Button* focus = m_phase == Phase::Running ? m_cancelButton
                    : m_phase == Phase::Done  ? m_doneButton
                                              : m_retryButton;
    return focus != nullptr ? focus->inputArea() : nullptr;
  }

  float BiometricEnrollSheet::computePadding(float scale) const {
    return Tokens::componentDialogAlertPadding * scale;
  }

  // Every way the sheet closes ends here: a running enrollment stops.
  void BiometricEnrollSheet::onSheetClose() {
    const bool running = m_phase == Phase::Running;
    auto cancel = std::move(m_request.cancel);
    m_request = {};
    clearNodePointers();
    if (running && cancel) {
      cancel();
    }
  }

  void BiometricEnrollSheet::applyPhase(bool refocus) {
    if (m_headline == nullptr) {
      return;
    }
    const bool face = m_request.face;
    std::string headline;
    std::string prompt;
    switch (m_phase) {
    case Phase::Running:
      headline = i18n::tr(face ? "setup-wizard.face-look" : "setup-wizard.finger-touch");
      prompt = m_prompt;
      break;
    case Phase::Done:
      headline = i18n::tr(face ? "settings.privacy.enroll-face-done" : "settings.privacy.enroll-finger-done");
      prompt = i18n::tr(face ? "settings.privacy.enroll-face-done-body" : "settings.privacy.enroll-finger-done-body");
      break;
    case Phase::Failed:
      headline = i18n::tr(face ? "settings.privacy.enroll-face-failed" : "settings.privacy.enroll-finger-failed");
      prompt = m_failure.empty() ? i18n::tr("settings.privacy.enroll-failed") : m_failure;
      break;
    }
    m_headline->setText(headline);
    m_promptLabel->setText(prompt);
    m_cancelButton->setVisible(m_phase == Phase::Running);
    m_closeButton->setVisible(m_phase == Phase::Failed);
    m_retryButton->setVisible(m_phase == Phase::Failed);
    m_doneButton->setVisible(m_phase == Phase::Done);
    if (refocus) {
      if (InputArea* area = initialFocusArea(); area != nullptr) {
        inputDispatcher().setFocus(area);
      }
      requestLayout();
    }
  }

  void BiometricEnrollSheet::setProgress(float progress) {
    m_progress = std::clamp(progress, 0.0F, 1.0F);
    if (m_fingerprint != nullptr) {
      m_fingerprint->setProgress(m_progress);
    }
    if (m_ring != nullptr) {
      m_ring->setProgress(m_progress);
      requestRedraw();
    }
  }

  void BiometricEnrollSheet::retry() {
    if (!isOpen() || m_phase != Phase::Failed) {
      return;
    }
    m_phase = Phase::Running;
    m_rejections = 0;
    m_failure.clear();
    m_prompt = i18n::tr(m_request.face ? "setup-wizard.face-turn" : "setup-wizard.finger-place");
    setProgress(0.0F);
    applyPhase(/*refocus=*/true);
    if (m_request.retry) {
      m_request.retry();
    }
  }

  void BiometricEnrollSheet::clearNodePointers() {
    m_root = nullptr;
    m_fingerprint = nullptr;
    m_ring = nullptr;
    m_headline = nullptr;
    m_promptLabel = nullptr;
    m_cancelButton = nullptr;
    m_closeButton = nullptr;
    m_retryButton = nullptr;
    m_doneButton = nullptr;
  }

} // namespace settings
