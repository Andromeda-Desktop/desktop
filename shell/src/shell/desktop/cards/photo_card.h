#pragma once

#include "core/files/directory_watcher.h"
#include "core/latest_request.h"
#include "shell/desktop/cards/photo_card_model.h"
#include "shell/desktop/cards/widget_card.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Glyph;
class Image;
class Label;

namespace desktop_cards {

  // A picture file as it was when the scan saw it: an edit in place changes `modified`.
  struct PhotoFile {
    std::string path;
    std::filesystem::file_time_type modified{};

    bool operator==(const PhotoFile&) const = default;
  };

  // The Photo desktop card: one picture, an hourly album, or a daily picture,
  // masked to its shape with the mockup's `kind:'art'` bevel and rim.
  class PhotoCard final : public WidgetCard {
  public:
    using PathWriter = std::function<void(const std::string& path)>;

    PhotoCard(desktop_widgets::WidgetSize size, PhotoSettings settings, DirectoryWatcher* dirWatcher);
    ~PhotoCard() override;

    void setPathWriter(PathWriter writer);
    void setPath(const std::string& path);
    // Called when files are dropped onto this card via DesktopIcons::onDropTarget.
    // Returns true if a supported picture or folder was accepted.
    [[nodiscard]] bool acceptDrop(const std::vector<std::filesystem::path>& paths);

    bool applySetting(
        const std::string& key, const WidgetSettingValue& value,
        const std::unordered_map<std::string, WidgetSettingValue>& allSettings, Renderer& renderer
    ) override;
    [[nodiscard]] std::vector<Image*> pictures() const override;

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;
    [[nodiscard]] float cornerRadius() const override;
    [[nodiscard]] float groundInset() const override;
    [[nodiscard]] float groundRadius() const override;
    void groundReady(bool empty) override;
    void onShownChanged(bool shown) override;

  private:
    void beginScan();
    void updateWatch();
    void stopWatch();
    void presentEmpty(Renderer& renderer, bool shown);
    void updateGround();
    void openChooser();
    void openViewer() const;

    PhotoSettings m_settings;
    DirectoryWatcher* m_dirWatcher = nullptr;
    DirectoryWatcher::WatchId m_watchId = -1;
    std::string m_watchedDir;
    PathWriter m_pathWriter;

    std::string m_scannedPath;
    bool m_scanInFlight = false;
    bool m_scanDirty = false;
    bool m_scanDone = false;
    bool m_isFolder = false;
    bool m_pathMissing = false;
    std::vector<PhotoFile> m_files;
    LatestRequest m_scanRequest;
    std::shared_ptr<void> m_alive = std::make_shared<int>(0);

    PhotoState m_state = PhotoState::Empty;
    PhotoFile m_current;
    std::string m_failedPath;
    std::string m_groundKey;
    std::string m_paintPath;
    bool m_synced = false;

    Node* m_emptyNode = nullptr;
    Image* m_dashedFrame = nullptr;
    Glyph* m_emptySymbol = nullptr;
    Label* m_emptyTitle = nullptr;
    Label* m_emptyLine = nullptr;
    float m_frameScale = 0.0F;
  };

} // namespace desktop_cards
