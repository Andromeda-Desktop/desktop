#include "shell/desktop/edit/widget_edit_view.h"

#include "design_tokens.h"
#include "i18n/i18n.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <ranges>

namespace desktop_edit {
  namespace {

    using desktop_widgets::WidgetBox;

    constexpr std::array kFilters = {
        GalleryFilter::ForYou, GalleryFilter::Time,    GalleryFilter::Weather, GalleryFilter::Music,
        GalleryFilter::Photos, GalleryFilter::Devices, GalleryFilter::Notes,   GalleryFilter::Plugins,
    };

    bool contains(const WidgetBox& box, float x, float y) {
      return x >= box.x && x < box.x + box.width && y >= box.y && y < box.y + box.height;
    }

    float within(float value, float low, float high) { return std::clamp(value, low, std::max(low, high)); }

    std::optional<Category> categoryOf(GalleryFilter filter) {
      switch (filter) {
      case GalleryFilter::ForYou:
      case GalleryFilter::Plugins:
        return std::nullopt;
      case GalleryFilter::Time:
        return Category::Time;
      case GalleryFilter::Weather:
        return Category::Weather;
      case GalleryFilter::Music:
        return Category::Music;
      case GalleryFilter::Photos:
        return Category::Photos;
      case GalleryFilter::Devices:
        return Category::Devices;
      case GalleryFilter::Notes:
        return Category::Notes;
      }
      return std::nullopt;
    }

  } // namespace

  EditMetrics EditMetrics::at(float scale) {
    return {
        .close = Tokens::componentDesktopEditClose * scale,
        .closeRoundInset = Tokens::componentDesktopEditCloseRoundInset * scale,
        .ringGap = Tokens::componentDesktopEditRingGap * scale,
        .panelGap = Tokens::componentDesktopEditPanelGap * scale,
        .panelHeight = Tokens::componentDesktopEditPanelHeight * scale,
        .buttonHeight = Tokens::componentDesktopEditButtonHeight * scale,
        .button = Tokens::componentDesktopEditButton * scale,
        .buttonWide = Tokens::componentDesktopEditButtonWide * scale,
        .segment = Tokens::componentDesktopEditSegment * scale,
        .edge = Tokens::componentDesktopEditEdge * scale,
        .gallerySide = Tokens::componentDesktopEditGallerySide * scale,
        .galleryWidth = Tokens::componentDesktopEditGalleryWidth * scale,
        .galleryHeight = Tokens::componentDesktopEditGalleryHeight * scale,
        .galleryPadding = Tokens::componentDesktopEditGalleryPadding * scale,
        .searchWidth = Tokens::componentDesktopEditSearchWidth * scale,
        .chipsLeft = Tokens::componentDesktopEditChipsLeft * scale,
        .chipGap = Tokens::componentDesktopEditChipGap * scale,
        .previewTop = Tokens::componentDesktopEditPreviewTop * scale,
        .previewHeight = Tokens::componentDesktopEditPreviewHeight * scale,
        .previewGap = Tokens::componentDesktopEditPreviewGap * scale,
        .captionTop = Tokens::componentDesktopEditCaptionTop * scale,
        .captionHeight = Tokens::spaceP16 * scale,
    };
  }

  View buildView(const ViewInput& input, const EditMetrics& m) {
    View view;
    const WidgetBox& usable = input.usable;
    for (const ViewWidget& widget : input.widgets) {
      if (input.lifted != widget.id) {
        view.items.push_back({.part = Part::Widget, .rect = widget.box, .id = widget.id});
      }
    }
    for (const ViewWidget& widget : input.widgets) {
      if (input.lifted == widget.id) {
        continue;
      }
      // On the corner; a round widget has none, so the button moves in to its rim.
      const bool round = widget.radius * 2.0F >= std::min(widget.box.width, widget.box.height) - 1.0F;
      const float centre = round ? m.closeRoundInset : 0.0F;
      const float x = within(widget.box.x + centre - m.close * 0.5F, 0.0F, input.screenWidth - m.close);
      const float y = within(widget.box.y + centre - m.close * 0.5F, 0.0F, input.screenHeight - m.close);
      view.items.push_back({.part = Part::Close, .rect = {x, y, m.close, m.close}, .id = widget.id});
    }

    const float width = std::min(m.galleryWidth, usable.width - 2.0F * m.gallerySide);
    const WidgetBox gallery{
        std::round(usable.x + (usable.width - width) * 0.5F), usable.y + usable.height - m.edge - m.galleryHeight, width,
        m.galleryHeight
    };
    view.items.push_back({.part = Part::Gallery, .rect = gallery});
    view.items.push_back(
        {.part = Part::Search,
         .rect = {gallery.x + m.galleryPadding, gallery.y + m.galleryPadding - m.ringGap, m.searchWidth, m.buttonHeight}}
    );
    float chip = gallery.x + m.chipsLeft;
    for (std::size_t i = 0; i < input.chipWidths.size(); ++i) {
      view.items.push_back(
          {.part = Part::Chip,
           .rect = {chip, gallery.y + m.galleryPadding - m.ringGap, input.chipWidths[i], m.buttonHeight},
           .index = static_cast<int>(i)}
      );
      chip += input.chipWidths[i] + m.chipGap;
    }
    view.strip = {
        gallery.x + m.galleryPadding, gallery.y + m.previewTop, gallery.width - 2.0F * m.galleryPadding,
        m.captionTop + m.captionHeight - m.previewTop
    };
    float total = 0.0F;
    for (const float tile : input.tileWidths) {
      total += tile + m.previewGap;
    }
    view.scrollMax = input.tileWidths.empty() ? 0.0F : std::max(0.0F, total - m.previewGap - view.strip.width);
    view.scroll = within(input.scroll, 0.0F, view.scrollMax);
    float tile = view.strip.x - view.scroll;
    for (std::size_t i = 0; i < input.tileWidths.size(); ++i) {
      view.items.push_back(
          {.part = Part::Tile,
           .rect = {tile, view.strip.y, input.tileWidths[i], m.previewHeight},
           .index = static_cast<int>(i)}
      );
      tile += input.tileWidths[i] + m.previewGap;
    }

    const float barWidth = 2.0F * m.button + m.buttonWide + 4.0F * m.panelGap;
    const WidgetBox bar{
        std::round(usable.x + (usable.width - barWidth) * 0.5F), usable.y + m.edge, barWidth, m.panelHeight
    };
    view.items.push_back({.part = Part::Bar, .rect = bar});
    const float buttonY = bar.y + (bar.height - m.buttonHeight) * 0.5F;
    float x = bar.x + m.panelGap;
    for (const auto [part, size] :
         {std::pair{Part::Undo, m.button}, std::pair{Part::Tidy, m.buttonWide}, std::pair{Part::Done, m.button}}) {
      view.items.push_back({.part = part, .rect = {x, buttonY, size, m.buttonHeight}});
      x += size + m.panelGap;
    }

    if (input.popover.has_value() && !input.popover->sizes.empty()) {
      const auto widget = std::ranges::find(input.widgets, input.popover->id, &ViewWidget::id);
      if (widget != input.widgets.end()) {
        const float popoverWidth =
            static_cast<float>(input.popover->sizes.size()) * m.segment + 2.0F * m.panelGap;
        const float below = widget->box.y + widget->box.height + m.ringGap + m.panelGap;
        const float above = widget->box.y - m.ringGap - m.panelGap - m.panelHeight;
        const float left = within(widget->box.x, usable.x, usable.x + usable.width - popoverWidth);
        const bool fitsBelow = below + m.panelHeight <= gallery.y || left + popoverWidth <= gallery.x
            || left >= gallery.x + gallery.width;
        const float top = fitsBelow && below + m.panelHeight <= usable.y + usable.height ? below : above;
        const WidgetBox popover{left, within(top, usable.y, usable.y + usable.height - m.panelHeight), popoverWidth,
                                m.panelHeight};
        view.items.push_back({.part = Part::Popover, .rect = popover, .id = widget->id});
        for (std::size_t i = 0; i < input.popover->sizes.size(); ++i) {
          view.items.push_back(
              {.part = Part::Size,
               .rect = {popover.x + m.panelGap + static_cast<float>(i) * m.segment,
                        popover.y + (popover.height - m.buttonHeight) * 0.5F, m.segment, m.buttonHeight},
               .id = widget->id,
               .index = static_cast<int>(i)}
          );
        }
      }
    }

    // Glass and widget surfaces lie under what this surface draws: a button under one would show through it.
    std::vector<WidgetBox> panels;
    if (input.held) {
      panels.push_back(*input.held);
    }
    for (const ViewItem& item : view.items) {
      if (item.part == Part::Gallery || item.part == Part::Bar || item.part == Part::Popover) {
        panels.push_back(item.rect);
      }
    }
    std::erase_if(view.items, [&panels](const ViewItem& item) {
      return item.part == Part::Close && std::ranges::any_of(panels, [&item](const WidgetBox& panel) {
               return item.rect.x < panel.x + panel.width && panel.x < item.rect.x + item.rect.width
                   && item.rect.y < panel.y + panel.height && panel.y < item.rect.y + item.rect.height;
             });
    });
    return view;
  }

  const ViewItem* hitTest(const View& view, float x, float y) {
    for (const ViewItem& item : std::views::reverse(view.items)) {
      WidgetBox rect = item.rect;
      if (item.part == Part::Tile) {
        if (!contains(view.strip, x, y)) {
          continue;
        }
        // The caption under a preview belongs to it.
        rect.height = view.strip.height;
      }
      if (contains(rect, x, y)) {
        return &item;
      }
    }
    return nullptr;
  }

  std::vector<FocusStop> focusOrder(const View& view, std::span<const std::string> widgetOrder) {
    std::vector<FocusStop> order;
    for (const std::string& id : widgetOrder) {
      order.push_back({.part = Part::Widget, .id = id});
    }
    for (const Part part : {Part::Size, Part::Undo, Part::Tidy, Part::Done, Part::Search, Part::Chip, Part::Tile}) {
      for (const ViewItem& item : view.items) {
        if (item.part == part) {
          order.push_back({.part = part, .id = item.id, .index = item.index});
        }
      }
    }
    return order;
  }

  FocusStop nextStop(std::span<const FocusStop> order, const std::optional<FocusStop>& from, bool backwards) {
    if (order.empty()) {
      return {};
    }
    const auto it = from.has_value() ? std::ranges::find(order, *from) : order.end();
    if (it == order.end()) {
      return backwards ? order.back() : order.front();
    }
    const auto index = static_cast<std::size_t>(it - order.begin());
    return order[(index + (backwards ? order.size() - 1 : 1)) % order.size()];
  }

  float scrollToTile(const View& view, std::span<const float> tileWidths, float gap, int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= tileWidths.size()) {
      return view.scroll;
    }
    float left = 0.0F;
    for (int i = 0; i < index; ++i) {
      left += tileWidths[static_cast<std::size_t>(i)] + gap;
    }
    const float right = left + tileWidths[static_cast<std::size_t>(index)];
    return within(within(view.scroll, right - view.strip.width, left), 0.0F, view.scrollMax);
  }

  std::string_view filterNameKey(GalleryFilter filter) noexcept {
    if (const auto category = categoryOf(filter)) {
      return categoryNameKey(*category);
    }
    return filter == GalleryFilter::Plugins ? "desktop-widgets.edit.plugins" : "desktop-widgets.edit.for-you";
  }

  std::vector<Offer> galleryOffers(
      GalleryFilter filter, std::string_view query, const Availability& available, std::span<const PluginKind> plugins
  ) {
    std::vector<Offer> offers;
    const std::optional<Category> category = categoryOf(filter);
    if (filter != GalleryFilter::Plugins) {
      for (const CatalogueEntry* entry : search(query, available)) {
        if (!category || entry->category == *category) {
          offers.push_back({std::string(entry->type), i18n::tr(entry->nameKey), entry});
        }
      }
    }
    if (category.has_value()) {
      return offers;
    }
    const std::string folded = foldQuery(query);
    for (const PluginKind& plugin : plugins) {
      if (foldQuery(plugin.name).contains(folded)) {
        offers.push_back({plugin.type, plugin.name, nullptr});
      }
    }
    return offers;
  }

  std::vector<GalleryFilter> galleryFilters(const Availability& available, std::span<const PluginKind> plugins) {
    std::vector<GalleryFilter> filters;
    for (const GalleryFilter filter : kFilters) {
      if (filter == GalleryFilter::ForYou || !galleryOffers(filter, {}, available, plugins).empty()) {
        filters.push_back(filter);
      }
    }
    return filters;
  }

} // namespace desktop_edit
