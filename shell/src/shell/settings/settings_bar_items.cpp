#include "shell/settings/settings_bar_items.h"

#include "bar/bar_settings.h"
#include "config/config_types.h"
#include "i18n/i18n.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/hover_tracker.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "shell/bar/bar_widget_registry.h"
#include "shell/settings/bar_shown_lanes.h"
#include "shell/settings/bar_widget_editor.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/hover_fade.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <utility>

namespace settings {
  namespace {

    constexpr std::array<std::string_view, 3> kLanes{"start", "center", "end"};
    // The narrowest column: room for a long name and its "×". It grows with the text.
    constexpr float kColumnMin = 192.0F;
    constexpr const float& kItemHeight = Tokens::sizeRowCompact;
    constexpr std::int32_t kLiftedZ = 5;

    // One item. Its plate and its "×" come while the pointer is on it or the keyboard in it; what "×" does is also in
    // the settings the item opens, for a finger.
    class Item final : public Flex, public HoverTracker {
    public:
      Item(float width, float scale) : m_fade(*this, [this](float shown) { show(shown); }) {
        setDirection(FlexDirection::Horizontal);
        setAlign(FlexAlign::Center);
        setMinWidth(width);
        setMaxWidth(width);
        setMinHeight(kItemHeight * scale);
        setRadius(Style::scaledRadius(Tokens::radiusR8, scale));
      }

      // Over the end of the item. While it is away a press there is the item's, and a screen reader still finds it.
      void addCross(std::unique_ptr<Node> cross, float scale) {
        m_cross = static_cast<Button*>(addChild(std::move(cross)));
        m_cross->setParticipatesInLayout(false);
        m_cross->setZIndex(1);
        m_cross->accessibleState().drawnElsewhere = true;
        m_crossSize = Tokens::sizeControlS * scale;
        show(m_fade.value());
      }

      void followFocus(Button& button) {
        button.setOnFocusChange([this](bool focused) {
          m_focused = focused && InputDispatcher::focusVisible();
          m_fade.set(m_hovered || m_focused);
        });
      }

      void hoverMoved(InputArea* area) override {
        m_hovered = area != nullptr;
        m_fade.set(m_hovered || m_focused);
      }

      [[nodiscard]] Button* cross() const noexcept { return m_cross; }

      // Off the card, under the pointer.
      void lift(bool lifted, float scale) {
        m_lifted = lifted;
        setZIndex(lifted ? kLiftedZ : 0);
        setElevation(lifted ? &Tokens::elevationE3 : nullptr, scale);
        show(m_fade.value());
      }

    protected:
      // A parent lays a Flex out through either of these.
      void doLayout(Renderer& renderer) override {
        Flex::doLayout(renderer);
        placeCross(renderer);
      }
      void doArrange(Renderer& renderer, const LayoutRect& rect) override {
        Flex::doArrange(renderer, rect);
        placeCross(renderer);
      }

    private:
      void placeCross(Renderer& renderer) {
        if (m_cross != nullptr) {
          const float inset = (height() - m_crossSize) * 0.5F;
          m_cross->arrange(
              renderer,
              {.x = Style::rtl() ? inset : width() - inset - m_crossSize,
               .y = inset,
               .width = m_crossSize,
               .height = m_crossSize}
          );
        }
      }

      void show(float shown) {
        setFill(m_lifted ? colorSpecFromRole(ColorRole::SolidRegular) : colorSpecFromRole(ColorRole::Fill2, shown));
        if (m_cross != nullptr) {
          const float cross = m_lifted ? 0.0F : shown;
          m_cross->setHitTestVisible(cross > 0.0F);
          m_cross->setOpacity(cross);
        }
      }

      Button* m_cross = nullptr;
      float m_crossSize = 0.0F;
      bool m_hovered = false;
      bool m_focused = false;
      bool m_lifted = false;
      HoverFade m_fade;
    };

    struct Lane {
      Flex* row = nullptr;
      Flex* grid = nullptr;  // the items, in columns
      Flex* place = nullptr; // where a dragged item would land
      std::vector<Item*> items;
      std::vector<std::uint32_t> slides;
      bool fixed = false;
    };

    struct Place {
      std::size_t lane = 0;
      std::size_t cell = 0; // among the items without the dragged one
      bool operator==(const Place&) const = default;
    };

    // The three parts while an item is dragged between them: the others make room, and the order changes once, on
    // letting go.
    struct Board {
      std::array<Lane, 3> lanes;
      std::size_t columns = 1;
      float column = 0.0F;
      float scale = 1.0F;

      Item* dragged = nullptr;
      Place from;
      Place to;
      bool moved = false;
      float startX = 0.0F;
      float startY = 0.0F;

      [[nodiscard]] float cellX(const Lane& lane, std::size_t cell) const {
        const float x = static_cast<float>(cell % columns) * column;
        return Style::rtl() ? lane.grid->width() - x - column : x;
      }
      [[nodiscard]] float cellY(std::size_t cell) const {
        return static_cast<float>(cell / columns) * kItemHeight * scale;
      }
      [[nodiscard]] std::size_t rows(std::size_t items) const {
        return std::max<std::size_t>(1, (items + columns - 1) / columns);
      }

      // The cell at this point of the scene, or the one the item came from outside every part.
      [[nodiscard]] Place at(float x, float y) const {
        for (std::size_t i = 0; i < lanes.size(); ++i) {
          const Lane& lane = lanes[i];
          float left = 0.0F;
          float top = 0.0F;
          Node::absolutePosition(lane.row, left, top);
          if (lane.fixed || x < left || x >= left + lane.row->width() || y < top || y >= top + lane.row->height()) {
            continue;
          }
          Node::absolutePosition(lane.grid, left, top);
          const float across = Style::rtl() ? left + lane.grid->width() - x : x - left;
          const auto step = [](float distance, float size) {
            return static_cast<std::size_t>(std::max(0.0F, std::floor(distance / size)));
          };
          const std::size_t cell =
              step(y - top, kItemHeight * scale) * columns + std::min(step(across, column), columns - 1);
          return {.lane = i, .cell = std::min(cell, lane.items.size() - (i == from.lane ? 1 : 0))};
        }
        return from;
      }

      void slide(Lane& lane, std::size_t index, float x, float y) {
        Item* item = lane.items[index];
        AnimationManager* manager = item->animationManager();
        if (manager == nullptr) {
          item->setTranslation(x, y);
          return;
        }
        const float fromX = item->translationX();
        const float fromY = item->translationY();
        if (fromX == x && fromY == y && lane.slides[index] == 0) {
          return;
        }
        manager->cancel(lane.slides[index]);
        lane.slides[index] = manager->animateSpatial(
            0.0F, 1.0F, Style::spring(Tokens::springMove),
            [item, fromX, fromY, x, y](float t) {
              item->setTranslation(std::lerp(fromX, x, t), std::lerp(fromY, y, t));
            },
            [slide = &lane.slides[index]] { *slide = 0; }, item
        );
      }

      // Every item to where it stands with the dragged one at `to`.
      void makeRoom() {
        for (std::size_t i = 0; i < lanes.size(); ++i) {
          Lane& lane = lanes[i];
          const bool here = dragged != nullptr && to.lane == i;
          const std::size_t others = lane.items.size() - (dragged != nullptr && from.lane == i ? 1 : 0);
          // No part gets lower while the pointer is on its way.
          const std::size_t high = std::max(rows(lane.items.size()), rows(others + (here ? 1 : 0)));
          lane.grid->setMinHeight(static_cast<float>(high) * kItemHeight * scale);
          lane.place->setVisible(here);
          if (here) {
            lane.place->setPosition(cellX(lane, to.cell), cellY(to.cell));
          }
          for (std::size_t k = 0; k < lane.items.size(); ++k) {
            if (lane.items[k] == dragged) {
              continue;
            }
            std::size_t cell = dragged != nullptr && from.lane == i && k > from.cell ? k - 1 : k;
            if (here && cell >= to.cell) {
              ++cell;
            }
            slide(lane, k, cellX(lane, cell) - cellX(lane, k), cellY(cell) - cellY(k));
          }
        }
      }

      void lift(bool lifted) {
        // Over the items of the other parts too.
        lanes[from.lane].row->setZIndex(lifted ? kLiftedZ : 0);
        lanes[from.lane].grid->setZIndex(lifted ? kLiftedZ : 0);
        dragged->lift(lifted, scale);
      }

      // Everything back in its place.
      void putBack() {
        if (dragged == nullptr) {
          return;
        }
        if (moved) {
          lift(false);
        }
        dragged = nullptr;
        moved = false;
        makeRoom();
      }
    };

    struct ItemLook {
      std::string name;
      std::string glyph;
      bool on = true;
    };

    std::string glyphOf(const Config& cfg, const std::vector<WidgetPickerEntry>& known, const std::string& name) {
      auto found = std::ranges::find(known, name, &WidgetPickerEntry::value);
      if (found == known.end()) {
        found = std::ranges::find(known, widgetTypeForReference(cfg, name), &WidgetPickerEntry::value);
      }
      return found != known.end() && !found->icon.empty() ? found->icon : std::string("puzzle");
    }

    bool widgetOn(const Config& cfg, const std::string& name) {
      const auto& widgets = cfg.features.get<BarWidgets>().byName;
      const auto widget = widgets.find(name);
      return widget == widgets.end() || widget->second.getBool("enabled", true);
    }

    // A group goes by what it holds and shows.
    ItemLook lookOf(
        const Config& cfg, const std::vector<WidgetPickerEntry>& known, const std::vector<std::string>& lanePath,
        const std::string& item
    ) {
      if (!isCapsuleGroupToken(item)) {
        return {
            .name = widgetReferenceInfo(cfg, item, false).title,
            .glyph = glyphOf(cfg, known, item),
            .on = widgetOn(cfg, item)
        };
      }
      ItemLook look{.name = {}, .glyph = "stack-2"};
      if (const auto group = barLaneGroup(cfg, lanePath, capsuleGroupTokenId(item)); group.has_value()) {
        look.on = group->enabled;
        for (const auto& member : group->members) {
          if (!widgetOn(cfg, member)) {
            continue;
          }
          if (look.name.empty()) {
            look.glyph = glyphOf(cfg, known, member);
          } else {
            look.name += ", ";
          }
          look.name += widgetReferenceInfo(cfg, member, false).title;
        }
      }
      if (look.name.empty()) {
        look.name = i18n::tr("settings.entities.widget.group.label");
      }
      return look;
    }

    float textWidth(const BarItemsContext& ctx, std::string_view text, float size, FontWeight weight) {
      return ctx.renderer != nullptr ? std::ceil(ctx.renderer->measureText(text, size, {.weight = weight}).width)
                                     : 0.0F;
    }

    void addHint(Flex& content, const Config& cfg, const BarWidgetEditorContext& editor, const BarItemsContext& ctx) {
      const float scale = editor.scale;
      auto line = ui::row(
          {.align = FlexAlign::Center,
           .gap = Tokens::spaceP4 * scale,
           .minHeight = Tokens::sizeControlS * scale,
           .fillWidth = true}
      );
      const bool undo = ctx.removed != nullptr
          && ctx.removed->has_value()
          && shownLane(cfg, (*ctx.removed)->path) == (*ctx.removed)->after;
      line->addChild(
          ui::label({
              .text = undo ? i18n::tr("settings.bar-page.removed", "item", (*ctx.removed)->name)
                           : i18n::tr("settings.bar-page.drag-note"),
              .fontSize = Style::fontSizeCaption * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = undo ? 1 : 3,
              .flexGrow = undo ? 0.0F : 1.0F,
          })
      );
      if (undo) {
        line->addChild(
            ui::button({
                .text = i18n::tr("settings.changes.undo"),
                .fontSize = Style::fontSizeCaption * scale,
                .variant = ButtonVariant::Ghost,
                .minHeight = Tokens::sizeControlS * scale,
                .paddingV = 0.0F,
                .paddingH = Tokens::spaceP8 * scale,
                .radius = Style::scaledRadiusSm(scale),
                .onClick =
                    [set = editor.setOverride, removed = ctx.removed] {
                      const BarRemoval back = **removed;
                      removed->reset();
                      set(back.path, back.before);
                    },
                .configure = [](Button& button) { button.label()->setFontWeight(FontWeight::SemiBold); },
            })
        );
      }
      content.addChild(std::move(line));
    }

  } // namespace

  Flex* addBarItems(Flex& content, const SettingEntry& entry, const BarItemsContext& ctx) {
    const BarWidgetEditorContext& editor = *ctx.editor;
    const Config& cfg = editor.config;
    const float scale = editor.scale;
    const auto known = widgetPickerEntries(cfg);
    const std::vector<std::string> first = entry.path; // {"bar", name, …, "start"}
    const auto pathOf = [&](std::size_t lane) {
      std::vector<std::string> path = first;
      path.back() = std::string(kLanes[lane]);
      return path;
    };
    // The items outlive the caller's editor; what it refers to is the window's and the config's.
    const auto held = std::make_shared<const BarWidgetEditorContext>(editor);

    // An item's plate reaches this far out of its column of symbols, to the end of the parts' names.
    const float inset = Tokens::spaceP8 * scale;
    const float bodySize = Style::fontSizeBody * scale;
    const float add = Tokens::sizeControlS * scale;
    float names = 0.0F;
    for (std::size_t i = 0; i < kLanes.size(); ++i) {
      names = std::max(names, textWidth(ctx, barLaneLabel(cfg, pathOf(i)), bodySize, FontWeight::SemiBold));
    }
    names += Tokens::spaceP16 * scale;
    const float room =
        std::max(0.0F, (metrics::liveContentWidth() - 2.0F * metrics::kGroupPaddingH) * scale - names - add);
    const float least = kColumnMin * scale * (ctx.renderer != nullptr ? ctx.renderer->textScale() : 1.0F);

    const auto board = std::make_shared<Board>();
    board->scale = scale;
    board->columns = std::max<std::size_t>(1, static_cast<std::size_t>(room / least));
    board->column = std::floor(room / static_cast<float>(board->columns));

    auto card = group::card(scale);
    for (std::size_t laneIndex = 0; laneIndex < kLanes.size(); ++laneIndex) {
      const std::vector<std::string> path = pathOf(laneIndex);
      const std::vector<std::string> items = shownLane(cfg, path);
      Lane& lane = board->lanes[laneIndex];
      // A screen's lane that follows the bar is changed only once it is made its own, in the lists under "More".
      lane.fixed = barLaneInherited(cfg, path);

      auto row = ui::row({
          .align = FlexAlign::Start,
          .paddingV = (metrics::kGroupRowHeight - kItemHeight) * 0.5F * scale,
          .fillWidth = true,
      });
      lane.row = row.get();
      auto name = ui::row({.align = FlexAlign::Center, .minHeight = kItemHeight * scale, .width = names});
      name->addChild(
          ui::label({
              .text = barLaneLabel(cfg, path),
              .fontSize = bodySize,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 1,
          })
      );
      row->addChild(std::move(name));

      auto grid = ui::row({
          .align = FlexAlign::Start,
          .wrap = true,
          .gap = 0.0F,
          .minHeight = kItemHeight * scale,
          .width = board->column * static_cast<float>(board->columns),
      });
      lane.grid = grid.get();
      auto place = ui::row({
          .fill = colorSpecFromRole(ColorRole::Fill2),
          .radius = Style::scaledRadius(Tokens::radiusR8, scale),
          .visible = false,
          .participatesInLayout = false,
      });
      place->setFrameSize(board->column, kItemHeight * scale);
      place->setHitTestVisible(false);
      lane.place = static_cast<Flex*>(grid->addChild(std::move(place)));
      lane.slides.assign(items.size(), 0);

      for (std::size_t index = 0; index < items.size(); ++index) {
        const std::string item = items[index];
        const bool group = isCapsuleGroupToken(item);
        const ItemLook look = lookOf(cfg, known, path, item);
        // A group is taken apart in its own settings, never with one press here.
        const bool removable = !lane.fixed && !group;

        auto node = std::make_unique<Item>(board->column, scale);
        Item* shown = node.get();
        const auto open = [held, first, item, group] {
          if (group) {
            if (held->openCapsuleGroupInspector) {
              held->openCapsuleGroupInspector(first, capsuleGroupTokenId(item));
            }
          } else if (held->openWidgetInspector) {
            held->openWidgetInspector(first, item);
          }
        };

        const std::string off = look.on ? std::string{} : i18n::tr("common.states.off");
        const float offSize = Style::fontSizeCaption * scale;
        const float offWidth = look.on ? 0.0F : textWidth(ctx, off, offSize, FontWeight::Normal) + inset;
        const float nameRoom = board->column
            - 2.0F * inset
            - Tokens::sizeSymbol * scale
            - inset
            - offWidth
            - (removable ? add + Tokens::spaceP4 * scale - inset : 0.0F);
        Button* handle = nullptr;
        auto press = ui::button({
            .out = &handle,
            .glyph = look.glyph,
            .glyphSize = Tokens::sizeSymbol * scale,
            .contentAlign = ButtonContentAlign::Start,
            .variant = ButtonVariant::Ghost,
            .minHeight = kItemHeight * scale,
            .paddingV = 0.0F,
            .paddingH = inset,
            .gap = inset,
            .radius = Style::scaledRadius(Tokens::radiusR8, scale),
            .flexGrow = 1.0F,
            // The keyboard's press; a drag that ends on the item is not one.
            .onClick = [open, board] {
              if (!board->moved) {
                open();
              }
            },
        });
        handle->setStateFillless(true);
        handle->setGlyphColor(colorSpecFromRole(ColorRole::Label2));
        handle->setAccessible(
            {.role = AccessibleRole::Button,
             .name = look.on ? look.name : look.name + ", " + off,
             .actionName = "press"}
        );
        handle->addChild(
            ui::label({
                .text = look.name,
                .fontSize = bodySize,
                .color = colorSpecFromRole(ColorRole::Label1),
                .maxWidth = std::max(1.0F, nameRoom),
                .maxLines = 1,
                .ellipsize = TextEllipsize::End,
            })
        );
        if (!look.on) {
          handle->addChild(
              ui::label(
                  {.text = off, .fontSize = offSize, .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}
              )
          );
          handle->setOpacity(0.5F);
        }
        shown->followFocus(*handle);
        if (!lane.fixed) {
          handle->setCursorShape(CursorShape::Grab);
          handle->setOnPress([board, shown, handle, held, first, laneIndex, index](float x, float y, bool pressed) {
            if (pressed) {
              board->dragged = shown;
              board->from = board->to = {.lane = laneIndex, .cell = index};
              board->moved = false;
              board->startX = x;
              board->startY = y;
              return;
            }
            if (board->dragged != shown) {
              return;
            }
            handle->setCursorShape(CursorShape::Grab);
            const Place to = board->to;
            if (!board->moved || to == board->from) {
              const bool moved = board->moved;
              board->putBack();
              shown->setTranslation(0.0F, 0.0F);
              board->moved = moved; // the click that follows is the end of a drag
              return;
            }
            board->dragged = nullptr;
            // Among all items of the lane, before which one.
            const std::size_t at = to.lane == laneIndex && to.cell >= index ? to.cell + 1 : to.cell;
            moveBarLaneEntry(*held, first, laneIndex, index, to.lane, at);
          });
          handle->setOnPointerMotion([board, shown, handle](float x, float y) {
            if (board->dragged != shown) {
              return;
            }
            if (!board->moved) {
              if (std::hypot(x - board->startX, y - board->startY) < Style::dragStartThreshold * board->scale) {
                return;
              }
              board->moved = true;
              board->lift(true);
              handle->setCursorShape(CursorShape::Grabbing);
              handle->inputArea()->clearTooltip();
              board->makeRoom();
            }
            float left = 0.0F;
            float top = 0.0F;
            Node::absolutePosition(handle, left, top);
            const Place to = board->at(left + x, top + y);
            shown->setTranslation(shown->translationX() + x - board->startX, shown->translationY() + y - board->startY);
            if (to != board->to) {
              board->to = to;
              board->makeRoom();
            }
          });
          handle->inputArea()->setOnCancel([board, shown, handle] {
            if (board->dragged == shown) {
              handle->setCursorShape(CursorShape::Grab);
              board->putBack();
              shown->setTranslation(0.0F, 0.0F);
            }
          });
        }
        if (group) {
          handle->setTooltip(look.name);
        }
        shown->addChild(std::move(press));
        if (removable) {
          shown->addCross(
              page_rows::iconButton(
                  "close", i18n::tr("settings.bar-page.take-off", "item", look.name), scale,
                  [set = editor.setOverride, removed = ctx.removed, path, items, index, name = look.name] {
                    std::vector<std::string> after = items;
                    after.erase(after.begin() + static_cast<std::ptrdiff_t>(index));
                    if (removed != nullptr) {
                      *removed = BarRemoval{.path = path, .before = items, .after = after, .name = name};
                    }
                    set(path, after);
                  }
              ),
              scale
          );
          shown->followFocus(*shown->cross());
        }
        lane.items.push_back(shown);
        grid->addChild(std::move(node));
      }
      row->addChild(std::move(grid));

      if (!lane.fixed) {
        row->addChild(ui::row({.flexGrow = 1.0F}));
        auto end = ui::row({.align = FlexAlign::Center, .minHeight = kItemHeight * scale});
        end->addChild(
            page_rows::iconButton(
                "add", i18n::tr("settings.entities.widget.add"), scale, [open = editor.openWidgetAddPopup, path] {
                  if (open) {
                    open(path);
                  }
                }
            )
        );
        row->addChild(std::move(end));
      }
      card->addChild(std::move(row));
    }
    group::rule(*card, scale);
    Flex* drawn = static_cast<Flex*>(content.addChild(std::move(card)));
    addHint(content, cfg, editor, ctx);
    return drawn;
  }

} // namespace settings
