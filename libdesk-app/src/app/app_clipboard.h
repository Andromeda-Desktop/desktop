#pragma once

#include "core/text_clipboard.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Display;

// Text copy and paste for Input controls in desk apps, over the window system clipboard. The text of each new clipboard
// is read ahead, off the main thread, when the compositor announces it; a paste during that read waits for it.
class AppClipboard final : public TextClipboard {
public:
  explicit AppClipboard(Display& display);
  ~AppClipboard() override;
  AppClipboard(const AppClipboard&) = delete;
  AppClipboard& operator=(const AppClipboard&) = delete;

  [[nodiscard]] std::optional<std::string> clipboardText() override { return m_text; }
  void setClipboardText(std::string text) override;
  void whenClipboardText(std::function<void(std::optional<std::string>)> done) override;
  void requestClipboardText(std::function<void(std::optional<std::string>)> done) override;
  [[nodiscard]] std::optional<std::string> primaryText() override;
  void setPrimaryText(std::string text) override;
  void requestPrimaryText(std::function<void(std::optional<std::string>)> done) override;

private:
  void refresh();
  void finishRead();

  Display& m_display;
  std::optional<std::string> m_text;
  unsigned m_generation = 0;
  bool m_reading = false; // m_text is the clipboard before the one being read
  std::vector<std::function<void(std::optional<std::string>)>> m_waiters;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
