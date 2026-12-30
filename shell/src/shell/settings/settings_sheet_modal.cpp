#include "shell/settings/settings_sheet_modal.h"

#include "core/deferred_call.h"
#include "render/core/renderer.h"
#include "shell/settings/settings_modal_host.h"
#include "tokens/dialog.h"

#include <algorithm>
#include <utility>

namespace settings {

  SettingsSheetModal::~SettingsSheetModal() {
    m_aliveGuard.reset();
    if (m_open) {
      close();
    }
  }

  void SettingsSheetModal::initialize(SettingsModalHost& host, std::function<void()> dismissSelectDropdown) {
    m_host = &host;
    m_dismissSelectDropdown = std::move(dismissSelectDropdown);
  }

  void SettingsSheetModal::open(SettingsSheetRequest request) {
    if (m_host == nullptr) {
      return;
    }
    if (m_open) {
      close();
    }
    m_sheet.configure(std::move(request));
    m_sheet.setScale(m_host->scale());
    const std::weak_ptr<void> aliveGuard = m_aliveGuard;
    SettingsModalRequest modal{
            .build =
                [this, aliveGuard] {
                  return m_sheet.build(
                      [this, aliveGuard] {
                        if (!aliveGuard.expired()) {
                          close();
                        }
                      },
                      [this, aliveGuard] {
                        if (!aliveGuard.expired() && m_dismissSelectDropdown) {
                          m_dismissSelectDropdown();
                        }
                      }
                  );
                },
            .measure =
                [this](Renderer& renderer, const SettingsModalLayoutSpace& space) {
                  const float padding = contentPadding();
                  const float minPanelWidth = m_sheet.minWidth() * m_sheet.scale();
                  const float widest = m_sheet.dialog() ? Tokens::componentDialogWidth : m_sheet.maxWidth();
                  const float maxPanelWidth =
                      std::min(widest * m_sheet.scale(), space.maxContentWidth + 2.0F * padding);
                  const float preferredPanelWidth = m_sheet.parentFraction() * space.windowWidth;
                  const float panelWidth = m_sheet.dialog()
                      ? std::min(Tokens::componentDialogWidth * m_sheet.scale(), maxPanelWidth)
                      : std::clamp(preferredPanelWidth, std::min(minPanelWidth, maxPanelWidth), maxPanelWidth);
                  const float contentWidth = std::max(1.0F, panelWidth - 2.0F * padding);
                  float contentHeight = m_sheet.naturalHeight(renderer, contentWidth, space.maxContentHeight);
                  if (m_sheet.fillParentHeight()) {
                    contentHeight = std::max(contentHeight, space.maxContentHeight);
                  }
                  return LayoutSize{
                      .width = contentWidth,
                      .height = std::min(contentHeight, space.maxContentHeight),
                  };
                },
            .arrange =
                [this](Renderer& renderer, float width, float height) { m_sheet.arrange(renderer, width, height); },
            .initialFocusArea = [this] { return m_sheet.initialFocusArea(); },
            .preDispatchKeyboard = [this](const KeyboardEvent& event) { return m_sheet.preDispatchKeyboard(event); },
            .requestClose =
                [this, aliveGuard] {
                  if (!aliveGuard.expired()) {
                    m_sheet.requestClose();
                  }
                },
            .onClosed =
                [this, aliveGuard] {
                  if (!aliveGuard.expired()) {
                    m_open = false;
                    m_modalId.reset();
                    m_sheet.notifyClosed();
                    m_sheet.clear();
                  }
                },
            .refresh =
                [this, aliveGuard](SettingsModalRequest& shown) {
                  if (aliveGuard.expired() || m_host->scale() == m_sheet.scale()) {
                    return false;
                  }
                  m_sheet.setScale(m_host->scale());
                  applyScale(shown);
                  return true;
                },
    };
    applyScale(modal);
    m_modalId = m_host->push(std::move(modal));
    m_open = m_modalId.has_value();
    if (!m_open) {
      m_sheet.clear();
    }
  }

  // Rulebook 9.10.
  float SettingsSheetModal::contentPadding() const {
    return (m_sheet.dialog() ? Tokens::componentDialogPadding : Tokens::spaceP24) * m_sheet.scale();
  }

  void SettingsSheetModal::applyScale(SettingsModalRequest& modal) const {
    modal.contentPadding = contentPadding();
    modal.windowMargin = 24.0F * m_sheet.scale();
    modal.scale = m_sheet.scale();
  }

  void SettingsSheetModal::close() {
    if (!m_open || m_host == nullptr) {
      return;
    }
    if (m_dismissSelectDropdown) {
      m_dismissSelectDropdown();
    }
    if (!m_modalId.has_value() || !m_host->pop(*m_modalId)) {
      return;
    }
  }

  InputArea* SettingsSheetModal::focusedArea() const noexcept {
    return m_host != nullptr ? m_host->focusedArea() : nullptr;
  }

  void SettingsSheetModal::setSheetTitle(std::string title) {
    m_sheet.setTitle(std::move(title));
    requestLayout();
  }

  void SettingsSheetModal::setStatusMessage(std::string message, bool error) {
    m_sheet.setStatusMessage(std::move(message), error);
    requestLayout();
  }

  void SettingsSheetModal::clearStatusMessage() { setStatusMessage({}, false); }

  void SettingsSheetModal::rebuildBody() {
    if (!m_open || m_host == nullptr) {
      return;
    }
    const std::weak_ptr<void> aliveGuard = m_aliveGuard;
    DeferredCall::callLater([this, aliveGuard] {
      if (!aliveGuard.expired() && m_open && m_host != nullptr && m_modalId.has_value() && m_host->isTop(*m_modalId)) {
        m_host->rebuildTop();
      }
    });
  }

  void SettingsSheetModal::resetScroll() { m_sheet.resetScroll(); }

  void SettingsSheetModal::requestLayout() {
    if (m_open && m_host != nullptr) {
      m_host->requestLayout();
    }
  }

  void SettingsSheetModal::requestRedraw() { requestLayout(); }

} // namespace settings
