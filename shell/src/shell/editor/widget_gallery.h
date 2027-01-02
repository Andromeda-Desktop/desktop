#pragma once

#include "render/core/texture_handle.h"
#include "shell/desktop/widget_offers.h"
#include "shell/editor/editor_chrome.h"
#include "shell/editor/widget_style.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

class DesktopWidgetFactory;
class RenderContext;
class RenderTarget;

// The widgets both editors offer: what there is for this side, its categories and search, and a still of each.
class WidgetGallery {
public:
  struct Still {
    TextureId texture;
    // Drawn anew, it keeps its texture and gets another revision.
    std::uint32_t revision = 0;
    // The slot it is drawn into.
    float width = 0.0F;
    float height = 0.0F;
    // The glass under it, within the slot; no radius: it draws none.
    desktop_widgets::WidgetBox body;
    float radius = 0.0F;
  };
  // A surface that is up, whose context the stills are drawn in, and the finest scale they are shown at.
  struct Shown {
    RenderTarget* target = nullptr;
    float contentScale = 1.0F;
  };
  struct Host {
    RenderContext& renderContext;
    std::function<const DesktopWidgetFactory*()> factory;
    std::function<float()> uiScale;
    std::function<Shown()> shown;
    // A still is new or looks different.
    std::function<void()> changed;
  };

  explicit WidgetGallery(Host host);
  ~WidgetGallery();
  WidgetGallery(const WidgetGallery&) = delete;
  WidgetGallery& operator=(const WidgetGallery&) = delete;

  // From the start: every category, no search.
  void open(editor::Side side);
  // The same place in it, drawn anew: for another scale or other screens.
  void reload();
  void close();

  void setFilter(desktop_edit::GalleryFilter filter);
  void setQuery(std::string_view query);

  [[nodiscard]] const std::vector<desktop_edit::Offer>& offers() const noexcept { return m_offers; }
  [[nodiscard]] const std::vector<desktop_edit::GalleryFilter>& filters() const noexcept { return m_filters; }
  [[nodiscard]] desktop_edit::GalleryFilter filter() const noexcept { return m_filter; }
  [[nodiscard]] const std::string& query() const noexcept { return m_query; }
  [[nodiscard]] bool offered(std::string_view type) const;
  // Of each offer's slot; every one is as high as the strip.
  [[nodiscard]] std::vector<float> widths() const;

  // Null while it is not drawn yet, which request() has done; no texture for an offer that shows its symbol.
  [[nodiscard]] const Still* still(const std::string& key) const;
  // Draws the missing and the changed stills one at a time, outside the frame that asks; `changed` tells when all are
  // there.
  void request();
  // A still of a placed widget with made-up facts, `part` times as large as its `box` (before the UI scale). `key` names
  // the widget, its box and `part`. Null while it is not drawn yet: asking has it drawn, one at a time, and `changed`
  // tells when those asked for are there. No texture for a widget without a still.
  [[nodiscard]] const Still*
  sample(const std::string& key, const GridWidgetState& widget, const desktop_widgets::WidgetExtent& box, float part);
  // The stills are drawn in the style too.
  void restyle();

private:
  struct Drawn;
  // What a still shows: the widget at its full size, and the slot it is drawn into.
  struct Subject {
    std::string type;
    desktop_edit::WidgetSettings settings;
    desktop_widgets::WidgetSize shape = desktop_widgets::WidgetSize::Small;
    // CatalogueEntry::still
    bool plain = false;
    desktop_widgets::WidgetExtent box;
    float width = 0.0F;
    float height = 0.0F;
  };

  void drawWanted();
  void update();
  [[nodiscard]] desktop_edit::WidgetSettings previewOf(desktop_edit::WidgetSettings settings) const;
  void renderStills();
  [[nodiscard]] Subject subjectOf(const desktop_edit::Offer& offer, float width) const;
  std::unique_ptr<Drawn> make(Subject subject, float contentScale, std::function<void()> stale);
  void render(Drawn& drawn);

  Host m_host;
  editor::Side m_side = editor::Side::Desktop;
  desktop_edit::GalleryFilter m_filter = desktop_edit::GalleryFilter::ForYou;
  std::string m_query;
  std::vector<std::string> m_available;
  std::vector<desktop_edit::PluginKind> m_plugins;
  std::vector<desktop_edit::GalleryFilter> m_filters;
  std::vector<desktop_edit::Offer> m_offers;
  std::unordered_map<std::string, std::unique_ptr<Drawn>> m_stills;
  bool m_pending = false;
  // Drawn since `changed` was told last.
  bool m_stillsChanged = false;
  std::unordered_map<std::string, std::unique_ptr<Drawn>> m_samples;
  std::deque<std::pair<std::string, Subject>> m_wanted;
  bool m_drawing = false;
  // None while closed.
  std::shared_ptr<int> m_open;
};
