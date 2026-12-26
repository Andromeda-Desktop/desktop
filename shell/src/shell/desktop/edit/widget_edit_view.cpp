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

    float rowWidth(std::span<const float> widths, float gap) {
      float total = 0.0F;
      for (const float width : widths) {
        total += width + gap;
      }
      return widths.empty() ? 0.0F : total - gap;
    }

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
      // On the leading corner; a round widget has none, so the button moves in to its rim.
      const bool round = widget.radius * 2.0F >= std::min(widget.box.width, widget.box.height) - 1.0F;
      const float inset = round ? m.closeRoundInset : 0.0F;
      const float corner = input.rtl ? widget.box.x + widget.box.width - inset : widget.box.x + inset;
      const float x = within(corner - m.close * 0.5F, 0.0F, input.screenWidth - m.close);
      const float y = within(widget.box.y + inset - m.close * 0.5F, 0.0F, input.screenHeight - m.close);
      view.items.push_back({.part = Part::Close, .rect = {x, y, m.close, m.close}, .id = widget.id});
    }

    // Laid out left to right, then turned within its panel.
    const auto placed = [&input](const WidgetBox& panel, WidgetBox rect) {
      if (input.rtl) {
        rect.x = 2.0F * panel.x + panel.width - rect.x - rect.width;
      }
      return rect;
    };
    std::optional<WidgetBox> blocker;
    switch (input.gallery) {
    case GalleryState::Open: {
      const float width = std::min(m.galleryWidth, usable.width - 2.0F * m.gallerySide);
      const WidgetBox gallery{
          std::round(usable.x + (usable.width - width) * 0.5F), usable.y + usable.height - m.edge - m.galleryHeight,
          width, m.galleryHeight
      };
      view.items.push_back({.part = Part::Gallery, .rect = gallery});
      const float headY = gallery.y + m.galleryPadding - m.ringGap;
      const float inner = std::max(0.0F, gallery.width - 2.0F * m.galleryPadding);
      const float foldSize = m.buttonHeight;
      const float searchWidth = std::min(m.searchWidth, std::max(0.0F, inner - foldSize - m.chipGap));
      view.items.push_back(
          {.part = Part::Search,
           .rect = placed(gallery, {gallery.x + m.galleryPadding, headY, searchWidth, m.buttonHeight})}
      );
      const float chipsRight = gallery.width - m.galleryPadding - foldSize - m.chipGap;
      view.chips =
          placed(gallery, {gallery.x + m.chipsLeft, headY, std::max(0.0F, chipsRight - m.chipsLeft), m.buttonHeight});
      view.chipScrollMax = std::max(0.0F, rowWidth(input.chipWidths, m.chipGap) - view.chips.width);
      view.chipScroll = within(input.chipScroll, 0.0F, view.chipScrollMax);
      float chip = gallery.x + m.chipsLeft - view.chipScroll;
      for (std::size_t i = 0; i < input.chipWidths.size(); ++i) {
        view.items.push_back(
            {.part = Part::Chip,
             .rect = placed(gallery, {chip, headY, input.chipWidths[i], m.buttonHeight}),
             .index = static_cast<int>(i)}
        );
        chip += input.chipWidths[i] + m.chipGap;
      }
      view.items.push_back(
          {.part = Part::HideGallery,
           .rect =
               placed(gallery, {gallery.x + gallery.width - m.galleryPadding - foldSize, headY, foldSize, foldSize})}
      );
      view.strip = {
          gallery.x + m.galleryPadding, gallery.y + m.previewTop, inner, m.captionTop + m.captionHeight - m.previewTop
      };
      view.scrollMax = std::max(0.0F, rowWidth(input.tileWidths, m.previewGap) - view.strip.width);
      view.scroll = within(input.scroll, 0.0F, view.scrollMax);
      float tile = view.strip.x - view.scroll;
      for (std::size_t i = 0; i < input.tileWidths.size(); ++i) {
        view.items.push_back(
            {.part = Part::Tile,
             .rect = placed(view.strip, {tile, view.strip.y, input.tileWidths[i], m.previewHeight}),
             .index = static_cast<int>(i)}
        );
        tile += input.tileWidths[i] + m.previewGap;
      }
      blocker = gallery;
      break;
    }
    case GalleryState::Folded: {
      const float maxPillWidth = std::max(0.0F, usable.width - 2.0F * m.edge);
      const float pillWidth = std::min(std::max(input.pillWidth, m.button), maxPillWidth);
      const WidgetBox pill{
          std::round(usable.x + (usable.width - pillWidth) * 0.5F), usable.y + usable.height - m.edge - m.panelHeight,
          pillWidth, m.panelHeight
      };
      view.items.push_back({.part = Part::ShowGallery, .rect = pill});
      blocker = pill;
      break;
    }
    case GalleryState::Away:
      break;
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
      view.items.push_back({.part = part, .rect = placed(bar, {x, buttonY, size, m.buttonHeight})});
      x += size + m.panelGap;
    }

    if (input.popover.has_value() && !input.popover->sizes.empty()) {
      const auto widget = std::ranges::find(input.widgets, input.popover->id, &ViewWidget::id);
      if (widget != input.widgets.end()) {
        const float popoverWidth =
            static_cast<float>(input.popover->sizes.size()) * m.segment + 2.0F * m.panelGap;
        const float below = widget->box.y + widget->box.height + m.ringGap + m.panelGap;
        const float above = widget->box.y - m.ringGap - m.panelGap - m.panelHeight;
        const float leading = input.rtl ? widget->box.x + widget->box.width - popoverWidth : widget->box.x;
        const float left = within(leading, usable.x, usable.x + usable.width - popoverWidth);
        const bool fitsBelow = !blocker.has_value()
            || below + m.panelHeight <= blocker->y
            || left + popoverWidth <= blocker->x
            || left >= blocker->x + blocker->width;
        const float top = fitsBelow && below + m.panelHeight <= usable.y + usable.height ? below : above;
        const WidgetBox popover{left, within(top, usable.y, usable.y + usable.height - m.panelHeight), popoverWidth,
                                m.panelHeight};
        view.items.push_back({.part = Part::Popover, .rect = popover, .id = widget->id});
        for (std::size_t i = 0; i < input.popover->sizes.size(); ++i) {
          view.items.push_back(
              {.part = Part::Size,
               .rect = placed(
                   popover,
                   {popover.x + m.panelGap + static_cast<float>(i) * m.segment,
                    popover.y + (popover.height - m.buttonHeight) * 0.5F, m.segment, m.buttonHeight}
               ),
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
      if (item.part == Part::Gallery
          || item.part == Part::ShowGallery
          || item.part == Part::Bar
          || item.part == Part::Popover) {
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
      } else if (item.part == Part::Chip && !view.overChips(x, y)) {
        continue;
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
    for (const Part part :
         {Part::Size, Part::Undo, Part::Tidy, Part::Done, Part::Search, Part::Chip, Part::HideGallery, Part::Tile,
          Part::ShowGallery}) {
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

  bool View::overChips(float x, float y) const { return contains(chips, x, y); }

  float scrollToShow(float scroll, float room, std::span<const float> widths, float gap, int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= widths.size()) {
      return scroll;
    }
    float left = 0.0F;
    for (int i = 0; i < index; ++i) {
      left += widths[static_cast<std::size_t>(i)] + gap;
    }
    const float right = left + widths[static_cast<std::size_t>(index)];
    return within(within(scroll, right - room, left), 0.0F, rowWidth(widths, gap) - room);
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
