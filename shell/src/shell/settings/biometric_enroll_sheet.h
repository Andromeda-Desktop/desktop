#pragma once

#include "platform/popup.h"
#include "ui/dialogs/dialog_popup_host.h"
#include "ui/signal.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class BiometricEnrollment;
class Button;
class CountdownRing;
class Display;
class Fingerprint;
class Flex;
class Label;
class RenderContext;
class UiSettings;

namespace settings {

  struct BiometricEnrollSheetRequest {
    // The Settings window: the sheet opens centred over it.
    PopupParent parent;
    // false = fingerprint.
    bool face = false;
    float scale = 1.0F;
    // The sheet closed while the enrollment ran (Cancel, Escape, the window closing): stop it.
    std::function<void()> cancel;
    // Try Again after a failure: start a new enrollment of the same kind.
    std::function<void()> retry;
  };

  // Settings › Privacy and Security: the sheet over the window while a face or fingerprint enrolls. It is a popup
  // surface with compositor glass (the shell popover glass), not an in-window modal, so the window shows through
  // it blurred. A fingerprint fills ridge by ridge with each accepted touch, shakes on a rejected one and glows when it
  // is stored; a face fills a ring around the face glyph. It ends on Done, or on Try Again after a failure.
  class BiometricEnrollSheet final : public DialogPopupHost {
  public:
    BiometricEnrollSheet() = default;
    ~BiometricEnrollSheet() override;

    void initialize(Display& display, const UiSettings& settings, RenderContext& renderContext);
    void open(BiometricEnrollSheetRequest request);
    void close();

    // Progress, prompt and rejected touches of the running enrollment.
    void sync(const BiometricEnrollment& enroll);
    // The enrollment ended; `failure` is the reason when the daemon gave one.
    void finished(bool ok, const std::string& failure);

  protected:
    void populateContent(Node* contentParent, std::uint32_t width, std::uint32_t height) override;
    void layoutSheet(float contentWidth, float contentHeight) override;
    void cancelToFacade() override {}
    [[nodiscard]] InputArea* initialFocusArea() override;
    [[nodiscard]] float computePadding(float scale) const override;
    void onSheetClose() override;

  private:
    enum class Phase : std::uint8_t { Running, Done, Failed };

    [[nodiscard]] std::unique_ptr<Node> buildFaceVisual();
    void applyGlass();
    // Headline, prompt and buttons for m_phase; refocus moves keyboard focus to the phase's main button.
    void applyPhase(bool refocus);
    void setProgress(float progress);
    void retry();
    void clearNodePointers();

    BiometricEnrollSheetRequest m_request;
    Phase m_phase = Phase::Running;
    float m_progress = 0.0F;
    int m_rejections = 0;
    std::string m_prompt;
    std::string m_failure;

    Signal<>::ScopedConnection m_glassConn;
    Flex* m_root = nullptr;
    Fingerprint* m_fingerprint = nullptr;
    CountdownRing* m_ring = nullptr;
    Label* m_headline = nullptr;
    Label* m_promptLabel = nullptr;
    Button* m_cancelButton = nullptr;
    Button* m_closeButton = nullptr;
    Button* m_retryButton = nullptr;
    Button* m_doneButton = nullptr;
  };

} // namespace settings
