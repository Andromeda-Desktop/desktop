#pragma once

#include "clipboard/clipboard_service.h"
#include "core/timer_manager.h"
#include "dbus/file_manager1.h"
#include "launcher/launcher_provider.h"
#include "launcher/provider_roles.h"
#include "util/bounded_cache.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class SessionBus;

// Clipboard history as a launcher mode (DESIGN.md "Launcher media modes"): newest first, pinned on top.
class ClipboardProvider : public LauncherProvider, public LauncherClipboardRole {
public:
  ClipboardProvider(ClipboardService* clipboard, SessionBus* bus, ActivationTokenRequest activationToken)
      : m_clipboard(clipboard), m_fileManager(bus), m_activationToken(std::move(activationToken)) {}

  [[nodiscard]] std::string_view defaultPrefix() const override { return "clip"; }
  [[nodiscard]] std::string_view id() const override { return "Clipboard"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "clipboard"; }
  [[nodiscard]] bool supportsAutoPaste() const override { return true; }

  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  void onLauncherOpened() override;
  void reset() override;
  void setResultsChangedCallback(std::function<void()> callback) override { m_onResultsChanged = std::move(callback); }

  // An unloaded payload decrypts first: activate returns false and the done callback closes the launcher.
  bool activate(const LauncherResult& result) override;
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;
  void setActivationDoneCallback(std::function<void(std::string, bool)> callback) override {
    m_onActivationDone = std::move(callback);
  }
  // Pin or unpin, and delete, by result id; the launcher's preview buttons call these.
  bool togglePinned(const LauncherResult& result);
  bool remove(const LauncherResult& result);
  // Opens an image entry in the default image viewer, from a plain copy in the state dir. These four finish through
  // the activation done callback (nothing copied) once the payload is read.
  void openImage(const LauncherResult& result);
  // A copied-files entry: opens the file of a one-file copy in its default app; copies its paths as text, one per
  // line; shows the first one in its folder.
  void openFile(const LauncherResult& result);
  void copyPaths(const LauncherResult& result);
  void reveal(const LauncherResult& result);
  [[nodiscard]] std::string onlyFile(const LauncherResult& result) const override;
  [[nodiscard]] std::string text(const LauncherResult& result) const override;
  void withText(const LauncherResult& result, std::function<void(const std::string&)> use) override;
  void requestThumbnail(const LauncherResult& result) override;
  // Loads the thumbnails of the newest image entries in the background, so the next open lists them in its first
  // frame. Call it when the history changes.
  void warmThumbnails() const;
  [[nodiscard]] std::size_t byteSize(const LauncherResult& result) const override;

private:
  [[nodiscard]] std::size_t indexOf(const LauncherResult& result) const;
  [[nodiscard]] std::size_t indexOfStorageId(std::string_view storageId) const;
  void loadNextThumbnail() const;

  // Runs `use` with the entry's file paths once its payload is read; finishes the activation when `use` succeeds.
  void withFilePaths(const LauncherResult& result, std::function<bool(const std::vector<std::filesystem::path>&)> use);

  ClipboardService* m_clipboard = nullptr;
  // Engaged while the launcher is open.
  ClipboardService::PayloadHold m_payloadHold;
  FileManager1 m_fileManager;
  ActivationTokenRequest m_activationToken;
  std::function<void()> m_onResultsChanged;
  std::function<void(std::string, bool)> m_onActivationDone;
  // Row thumbnails as data URIs (the texture cache decodes them off the main thread), by storage id; empty while one
  // loads. They load one per timer tick when the history changes: a payload read decrypts it from disk.
  // The history's byte budget bounds it: the cap is above that budget as base64, so a listed row never leaves.
  mutable BoundedCache<std::string, std::string> m_thumbs{
      "launcher.clip-thumbs", {.bytes = 384 * 1024 * 1024}, [](const std::string& uri) { return uri.size(); }
  };
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  mutable std::vector<std::string> m_pendingThumbs;
  mutable Timer m_thumbTimer;
};
