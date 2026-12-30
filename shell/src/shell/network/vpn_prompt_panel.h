#pragma once

#include "design_tokens.h"
#include "shell/panel/panel.h"
#include "tokens/dialog.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class Button;
class Flex;
class Input;
class InputArea;
class Label;
class NetworkSecretAgent;
class Renderer;

// Asks for what a VPN needs to connect: a password, a one-time code. It shows the network agent's pending
// request; closing it any other way than Connect cancels that request.
class VpnPromptPanel : public Panel {
public:
  static constexpr auto kPanelId = "vpn-prompt";

  // `closed` runs when the window is gone, for a request that arrived while it closed.
  VpnPromptPanel(std::function<NetworkSecretAgent*()> agentProvider, std::function<void()> closed);

  // The id of the request that the open window asks for; 0 when closed.
  [[nodiscard]] std::uint64_t shownRequest() const noexcept { return m_shownRequest; }

  void create() override;
  void onClose() override;

  [[nodiscard]] float preferredWidth() const override { return scaled(Tokens::componentDialogAuthWidth); }
  [[nodiscard]] float preferredHeight() const override { return scaled(640.0F); }
  [[nodiscard]] bool fitsContentHeight() const noexcept override { return true; }
  [[nodiscard]] float measureContentHeight(Renderer& renderer, float contentWidth) override;
  [[nodiscard]] LayerShellLayer layer() const override { return LayerShellLayer::Overlay; }
  [[nodiscard]] LayerShellKeyboard keyboardMode() const override { return LayerShellKeyboard::Exclusive; }
  [[nodiscard]] bool dismissOnOutsideClick() const override { return false; }
  [[nodiscard]] std::string panelScreenPosition() const override { return "center"; }
  [[nodiscard]] InputArea* initialFocusArea() const override;
  [[nodiscard]] bool handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) override;

private:
  void onPanelCardOpacityChanged(float opacity) override;
  void doLayout(Renderer& renderer, float width, float height) override;
  void showRequest();
  void updateSubmit();
  // Enter: to the next empty field, or Connect.
  void advanceFrom(std::size_t index);
  void submit();
  void cancel();
  void wipeInputs();

  std::function<NetworkSecretAgent*()> m_agentProvider;
  std::function<void()> m_closed;
  std::uint64_t m_shownRequest = 0; // 0: none
  Flex* m_rootLayout = nullptr;
  Flex* m_fieldsLayout = nullptr;
  Label* m_titleLabel = nullptr;
  Label* m_messageLabel = nullptr;
  Button* m_submitButton = nullptr;
  std::vector<Input*> m_inputs; // in the order of the request's fields
};
