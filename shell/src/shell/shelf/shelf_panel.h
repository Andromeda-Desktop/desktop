#pragma once

#include "dbus/file_manager1.h"
#include "render/core/thumbnail_service.h"
#include "shell/panel/panel.h"
#include "shell/shelf/listing.h"
#include "shell/shelf/shelf_edge.h"
#include "shell/shelf/shelf_store.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/virtual_grid_view.h"
#include "platform/input_events.h"

#include <map>

class Button;
class DragIconSurface;
class FileModelView;
class Input;
class QuickLookClient;
class Segmented;
class ToastOverlay;

namespace shelf {
  class ShelfPanel final : public Panel {
  public:
    ShelfPanel(ShellWaylandConnection&, ConfigService&, RenderContext&, Dock&, ToastOverlay&, ThumbnailService&, SessionBus*);
    ~ShelfPanel() override;
    void start(DirectoryWatcher&);
    void lock(bool);
    bool pointer(const PointerEvent& event) { return m_edge.pointer(event); }

    void create() override;
    void onOpen(std::string_view) override;
    void onClose() override;
    float preferredWidth() const override;
    float preferredHeight() const override;
    bool fitsContentHeight() const noexcept override { return true; }
    float measureContentHeight(Renderer&, float) override;
    bool panelOpenNearClick() const override { return true; }
    InputArea* initialFocusArea() const override;
    bool isContextActive(std::string_view) const override;
    bool handleGlobalKey(std::uint32_t key, std::uint32_t mods, bool pressed, bool preedit) override;
    bool interceptPointerEvent(const PointerEvent&, float, float) override;
    void doLayout(Renderer&, float width, float height) override;
    void doUpdate(Renderer&) override;
  private:
    class Adapter;
    void changed();
    void syncHeld(bool animate = false);
    void select(Tab);
    void requestList();
    void display(Listing, bool refresh = false);
    void choose(bool tray, std::size_t index, bool focus);
    void open(std::filesystem::path);
    void showAll();
    void setExpanded(bool);
    void syncBrowseChrome();
    void goBrowse(std::filesystem::path, bool resetSearch = true);
    void presentFolder(bool preserveSelection);
    void clearPress();
    void releaseImages();
    void syncImages(Renderer&);
    void onDrag(const ShellWaylandConnection::ShelfDrag&);
    void beginDrag();
    void prepareIcon(RenderContext&);
    ShellWaylandConnection& m_wayland;
    ConfigService& m_config;
    Dock& m_dock;
    ThumbnailService& m_thumbnails;
    ThumbnailService::Subscription m_pending;
    FileManager1 m_manager;
    std::unique_ptr<QuickLookClient> m_preview;
    ToastOverlay& m_toast;
    std::uint64_t m_undoReceipt = 0;
    Store m_store;
    Edge m_edge;
    Timer m_search;
    Tab m_tab = Tab::Recent;
    bool m_open = false, m_inTray = false, m_queued = false, m_expanded = false;
    DirectoryWatcher* m_dirs = nullptr;
    std::unique_ptr<FileModelView> m_browseView;
    std::filesystem::path m_browseDirectory;
    std::array<std::optional<std::filesystem::path>, 3> m_browseLocations;
    std::size_t m_index = 0;
    std::uint64_t m_sequence = 0;
    std::string m_query;
    Listing m_listing;
    struct CompactView {
      Tab tab;
      std::string query;
      Listing listing;
      std::size_t index;
      float offset;
    };
    std::optional<CompactView> m_compactView;
    std::array<Listing, 3> m_last;
    Paths m_held;
    // Only visible positions survive until the next layout, never the entire listing.
    std::map<std::filesystem::path, std::pair<float, float>> m_previous;
    bool m_reflow = false;
    std::vector<Id> m_ids;
    std::unique_ptr<Adapter> m_parked, m_results;
    Flex* m_layout = nullptr;
    Flex* m_header = nullptr;
    Button* m_bundle = nullptr;
    Button* m_more = nullptr;
    Button* m_expand = nullptr;
    Flex* m_pathRow = nullptr;
    Button* m_parent = nullptr;
    Label* m_location = nullptr;
    Label* m_status = nullptr;
    VirtualGridView* m_tray = nullptr;
    VirtualGridView* m_grid = nullptr;
    Segmented* m_tabs = nullptr;
    Input* m_input = nullptr;
    wl_surface* m_target = nullptr;
    ScrollView::DragHover m_hover;
    std::vector<std::string> m_visible;
    std::optional<PointerEvent> m_press;
    std::string m_dragData;
    std::vector<Id> m_dragIds;
    std::shared_ptr<Transfer> m_transfer;
    std::unique_ptr<DragIconSurface> m_icon;
    std::unique_ptr<Node> m_face;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };
}
