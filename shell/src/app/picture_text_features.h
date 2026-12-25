#pragma once

#include "core/timer_manager.h"
#include "picture_text/copy_text.h"
#include "picture_text/picture_text_client.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

class ClipboardService;
class IpcService;

// Copy text from pictures (docs/copy-text.md): ties its notices and script models to the shell's clipboard, island,
// Settings and shortcut. Nothing is asked of the service until one of them is used.
class PictureTextFeatures {
public:
  struct Services {
    ClipboardService& clipboard;
    // Empty without speech.
    std::function<void(const std::string& text)> readAloud;
    std::function<void()> openSettings;
    // What notice() or download() return changed.
    std::function<void()> activityChanged;
    // The list of scripts changed.
    std::function<void()> modelsChanged;
    std::function<bool()> locked;
  };

  PictureTextFeatures(std::unique_ptr<PictureTextClient> client, Services services);
  PictureTextFeatures(const PictureTextFeatures&) = delete;
  PictureTextFeatures& operator=(const PictureTextFeatures&) = delete;

  void registerIpc(IpcService& ipc);
  // Where every read of the shell ends: the text goes to the clipboard and the island says how it went.
  void copyTextResult(PictureTextRead read) { m_copy.copyTextResult(std::move(read)); }
  [[nodiscard]] std::optional<LiveActivity> notice() { return m_copy.notice(); }
  [[nodiscard]] std::optional<LiveActivity> download() { return m_copy.download(); }
  [[nodiscard]] PictureTextModels& models() noexcept { return m_models; }

private:
  // The shortcut copy-text. The capture session that draws the frame is not wired here yet.
  void copyTextFromScreen();
  [[nodiscard]] CopyText::Hooks copyHooks();
  // From the next loop turn: the caller may be a button of the card that shows the activity.
  void refresh();

  Services m_services;
  std::unique_ptr<PictureTextClient> m_client;
  PictureTextModels m_models;
  Timer m_timer;
  CopyText m_copy;
  bool m_refreshing = false;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
