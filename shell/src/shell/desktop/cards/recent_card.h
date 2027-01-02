#pragma once

#include "core/files/file_info.h"
#include "core/timer_manager.h"
#include "render/core/thumbnail_service.h"
#include "shell/desktop/cards/widget_card.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class DirectoryWatcher;
class FileIcon;

namespace desktop_cards {

  struct RecentFile {
    std::filesystem::path path;
    FileInfo info;

    bool operator==(const RecentFile&) const = default;
  };

  // How many files a card of this size shows.
  [[nodiscard]] std::size_t recentRows(desktop_widgets::WidgetSize size);

  // The files used last: what apps opened, downloads and screenshots. A press opens one, and a drag takes it along.
  class RecentCard final : public WidgetCard {
  public:
    struct Services {
      // Null: a file has the icon of its kind, never its picture.
      ThumbnailService* thumbnails = nullptr;
      DirectoryWatcher* dirs = nullptr;
      // The one the user set; empty for the usual one.
      std::function<std::string()> screenshotFolder;
    };
    RecentCard(desktop_widgets::WidgetSize size, Services services);
    ~RecentCard() override;

    [[nodiscard]] std::optional<std::filesystem::path> fileAt(float x, float y) const override;

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    void onShownChanged(bool shown) override;

  private:
    struct Entry {
      std::unique_ptr<Button> button;
      // The icon is made anew for another size.
      Node* holder = nullptr;
      FileIcon* icon = nullptr;
      Label* name = nullptr;
    };

    [[nodiscard]] std::string screenshots() const;
    void read();
    void readSoon();
    void watch(const std::filesystem::path& folder, std::string only);
    void drawIcon(Entry& entry, const RecentFile& file, Renderer& renderer, float x, float y, float side);
    void dropIcons();

    Services m_services;
    ThumbnailService::Subscription m_uploads;
    int m_peek = -1;
    std::vector<int> m_watches;
    Timer m_settle;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);

    std::vector<RecentFile> m_files;
    bool m_read = false;
    bool m_changed = true;
    float m_iconSide = 0.0F;

    Label* m_title = nullptr;
    std::vector<Entry> m_entries;
  };

} // namespace desktop_cards
