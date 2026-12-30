#include "shell/settings/settings_bar_picture.h"

#include "config/config_types.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "shell/settings/bar_shown_lanes.h"
#include "shell/settings/bar_widget_editor.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/bar/bar_widget_registry.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/image.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>

namespace settings {
  namespace {

    constexpr std::array<std::string_view, 3> kLanes{"start", "center", "end"};
    constexpr float kPanelTint = 0.75F;

    // The drawing: the wallpaper covers whatever height the chips take.
    class Stage final : public Flex {
    public:
      Node* backdrop = nullptr;

    protected:
      // A parent lays a Flex out through either of these.
      void doLayout(Renderer& renderer) override {
        Flex::doLayout(renderer);
        cover();
      }
      void doArrange(Renderer& renderer, const LayoutRect& rect) override {
        Flex::doArrange(renderer, rect);
        cover();
      }

    private:
      void cover() {
        if (backdrop != nullptr) {
          backdrop->setPosition(0.0F, 0.0F);
          backdrop->setSize(width(), height());
        }
      }
    };

    // The narrowest a lane stands: room for a long name. Without room for three of those, one that holds nothing keeps
    // its name and a place to drop into. Both grow with the text.
    constexpr float kLaneMin = 168.0F;
    constexpr float kEmptyLaneMin = 84.0F;

    // The room shared by what the lanes hold, none under its narrowest; nothing when they do not fit beside each other.
    std::optional<std::array<float, 3>>
    laneWidths(const std::array<std::size_t, 3>& held, float room, float textScale) {
      std::array<float, 3> least{};
      least.fill(kLaneMin * textScale);
      const auto fit = [&] { return least[0] + least[1] + least[2] <= room; };
      if (!fit()) {
        for (std::size_t i = 0; i < held.size(); ++i) {
          if (held[i] == 0) {
            least[i] = kEmptyLaneMin * textScale;
          }
        }
      }
      if (!fit()) {
        return std::nullopt;
      }
      // "+" takes a place too.
      const auto weight = [&](std::size_t i) { return static_cast<float>(held[i] + 1); };
      std::array<float, 3> widths{};
      float left = room;
      float shared = weight(0) + weight(1) + weight(2);
      // What a lane at its narrowest takes over its share, the others give, which can bring one of them there too.
      for (bool again = true; again;) {
        again = false;
        for (std::size_t i = 0; i < held.size(); ++i) {
          if (widths[i] == 0.0F && left * weight(i) / shared < least[i]) {
            widths[i] = least[i];
            left -= least[i];
            shared -= weight(i);
            again = shared > 0.0F;
          }
        }
      }
      for (std::size_t i = 0; i < held.size(); ++i) {
        if (widths[i] == 0.0F) {
          widths[i] = left * weight(i) / shared;
        }
      }
      return widths;
    }

    struct Lane {
      Flex* column = nullptr;
      Flex* chips = nullptr; // wraps the chips and "+"
      Flex* mark = nullptr;  // where a dragged chip would land
      Node* add = nullptr;   // "+"
      std::vector<Node*> nodes;
    };

    struct Drop {
      std::size_t lane = 0;
      std::size_t at = 0;
    };

    struct Drag {
      bool active = false;
      bool moved = false;
      float startX = 0.0F;
      float startY = 0.0F;
      std::optional<Drop> drop;
    };

    using Lanes = std::array<Lane, 3>;

    // Where a chip dropped at this point of the scene lands: after every chip that reads before the point.
    std::optional<Drop> dropAt(const Lanes& lanes, float x, float y) {
      for (std::size_t i = 0; i < lanes.size(); ++i) {
        const Lane& lane = lanes[i];
        float left = 0.0F;
        float top = 0.0F;
        Node::absolutePosition(lane.column, left, top);
        if (x < left || x >= left + lane.column->width() || y < top || y >= top + lane.column->height()) {
          continue;
        }
        Drop drop{.lane = i, .at = 0};
        for (const Node* chip : lane.nodes) {
          float chipX = 0.0F;
          float chipY = 0.0F;
          Node::absolutePosition(chip, chipX, chipY);
          const bool above = chipY + chip->height() <= y;
          const bool before = chipY <= y && chipX + chip->width() * 0.5F < x;
          if (above || before) {
            ++drop.at;
          }
        }
        return drop;
      }
      return std::nullopt;
    }

    void showMark(const Lanes& lanes, const std::optional<Drop>& drop) {
      for (std::size_t i = 0; i < lanes.size(); ++i) {
        const Lane& lane = lanes[i];
        const bool here = drop.has_value() && drop->lane == i;
        lane.mark->setVisible(here);
        if (!here) {
          continue;
        }
        const float wide = lane.mark->width();
        if (lane.nodes.empty()) {
          const float beside = lane.add != nullptr ? lane.add->x() - wide * 1.5F : 0.0F;
          lane.mark->setPosition(std::max(0.0F, beside), 0.0F);
        } else if (drop->at < lane.nodes.size()) {
          const Node* chip = lane.nodes[drop->at];
          lane.mark->setPosition(chip->x() - wide * 1.5F, chip->y());
        } else {
          const Node* chip = lane.nodes.back();
          lane.mark->setPosition(chip->x() + chip->width() + wide * 0.5F, chip->y());
        }
      }
    }

    std::string chipName(const Config& cfg, const std::string& name) {
      return isCapsuleGroupToken(name) ? i18n::tr("settings.entities.widget.group.label")
                                       : widgetReferenceInfo(cfg, name, false).title;
    }

    std::string chipGlyph(const Config& cfg, const std::vector<WidgetPickerEntry>& known, const std::string& name) {
      if (isCapsuleGroupToken(name)) {
        return "stack-2";
      }
      auto found = std::ranges::find(known, name, &WidgetPickerEntry::value);
      if (found == known.end()) {
        const auto& widgets = cfg.features.get<BarWidgets>().byName;
        if (const auto widget = widgets.find(name); widget != widgets.end()) {
          found = std::ranges::find(known, widget->second.type, &WidgetPickerEntry::value);
        }
      }
      return found != known.end() && !found->icon.empty() ? found->icon : std::string("puzzle");
    }

  } // namespace

  Flex* addBarPicture(Flex& content, const SettingEntry& entry, const BarPictureContext& ctx) {
    const BarWidgetEditorContext& editor = *ctx.editor;
    const Config& cfg = editor.config;
    const float scale = editor.scale;
    const auto known = widgetPickerEntries(cfg);
    const std::vector<std::string> first = entry.path; // {"bar", name, …, "start"}
    // The chips outlive the caller's editor; what it refers to is the window's and the config's.
    const auto held = std::make_shared<const BarWidgetEditorContext>(editor);

    auto stage = std::make_unique<Stage>();
    stage->setDirection(FlexDirection::Vertical);
    stage->setAlign(FlexAlign::Stretch);
    stage->setFillWidth(true);
    stage->setPadding(Tokens::spaceP16 * scale);
    stage->setFill(colorSpecFromRole(ColorRole::Fill1));
    stage->setRadius(Style::scaledRadius(Tokens::radiusR12, scale));
    if (ctx.renderer != nullptr && !ctx.wallpaper.empty()) {
      Image* image = nullptr;
      auto back = ui::image({
          .out = &image,
          .fit = ImageFit::Cover,
          .radius = Style::scaledRadius(Tokens::radiusR12, scale),
          .participatesInLayout = false,
      });
      back->setHitTestVisible(false);
      if (image->load(*ctx.renderer, ctx.wallpaper, picture::wallpaperRequest(512)) != ImageLoad::Failed) {
        stage->backdrop = stage->addChild(std::move(back));
      }
    }

    std::array<std::size_t, 3> holds{};
    for (std::size_t i = 0; i < kLanes.size(); ++i) {
      std::vector<std::string> path = first;
      path.back() = std::string(kLanes[i]);
      holds[i] = shownLane(cfg, path).size();
    }
    // Inside the drawing's padding and the panel's, which also stands between the lanes.
    const float room = std::max(0.0F, metrics::liveContentWidth() - 2.0F * (Tokens::spaceP16 + Tokens::spaceP12));
    const float textScale = ctx.renderer != nullptr ? ctx.renderer->textScale() : 1.0F;
    // A window too narrow for the lanes beside each other has them one under the other, each over the whole width.
    const auto beside = laneWidths(holds, room - 2.0F * Tokens::spaceP12, textScale);

    auto panel = ui::flex(
        beside.has_value() ? FlexDirection::Horizontal : FlexDirection::Vertical,
        {
            .align = FlexAlign::Stretch,
            .gap = Tokens::spaceP12 * scale,
            .padding = Tokens::spaceP12 * scale,
            // See-through over the wallpaper, as the bar's own glass is.
            .fill = colorSpecFromRole(materialRole(), Style::reduceTransparency() ? 1.0F : kPanelTint),
            .radius = Style::scaledRadius(Tokens::radiusR12, scale),
            .fillWidth = true,
        }
    );

    const auto lanes = std::make_shared<Lanes>();
    for (std::size_t laneIndex = 0; laneIndex < kLanes.size(); ++laneIndex) {
      std::vector<std::string> path = first;
      path.back() = std::string(kLanes[laneIndex]);
      const std::vector<std::string> items = shownLane(cfg, path);
      // A screen's lane that follows the bar is changed only once it is made its own, in the lists under "More".
      const bool fixed = barLaneInherited(cfg, path);
      const FlexJustify side = laneIndex == 0 ? FlexJustify::Start
          : laneIndex == 1                    ? FlexJustify::Center
                                              : FlexJustify::End;

      const float laneWidth = (beside.has_value() ? (*beside)[laneIndex] : room) * scale;
      auto column = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .width = laneWidth});
      auto caption = ui::row({.justify = side, .fillWidth = true});
      caption->addChild(
          ui::label({
              .text = barLaneLabel(cfg, path),
              .fontSize = Style::fontSizeCaption * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label2),
          })
      );
      column->addChild(std::move(caption));
      auto chips = ui::row(
          {.align = FlexAlign::Center,
           .justify = side,
           .wrap = true,
           .gap = Tokens::spaceP8 * scale,
           .fillWidth = true}
      );
      Lane& lane = (*lanes)[laneIndex];
      lane.column = column.get();
      lane.chips = chips.get();

      for (std::size_t index = 0; index < items.size(); ++index) {
        const std::string item = items[index];
        const std::string name = chipName(cfg, item);
        const bool group = isCapsuleGroupToken(item);
        bool enabled = true;
        const auto& widgets = cfg.features.get<BarWidgets>().byName;
        if (const auto widget = widgets.find(item); widget != widgets.end()) {
          enabled = widget->second.getBool("enabled", true);
        }

        auto chip = ui::row({
            .align = FlexAlign::Center,
            .fill = colorSpecFromRole(ColorRole::Fill2),
            .radius = Style::scaledRadius(Tokens::radiusR8, scale),
        });
        const auto open = [held, first, item, group] {
          if (group) {
            if (held->openCapsuleGroupInspector) {
              held->openCapsuleGroupInspector(first, capsuleGroupTokenId(item));
            }
          } else if (held->openWidgetInspector) {
            held->openWidgetInspector(first, item);
          }
        };
        const auto drag = std::make_shared<Drag>();
        // A group is taken apart in its own settings, never with one press here.
        const bool removable = !fixed && !group;
        const float crossWidth = removable ? Tokens::sizeControlS * scale : 0.0F;
        Button* handle = nullptr;
        auto press = ui::button({
            .out = &handle,
            .text = name,
            .glyph = chipGlyph(cfg, known, item),
            .fontSize = Style::fontSizeBody * scale,
            .glyphSize = Tokens::sizeSymbolInline * scale,
            .variant = ButtonVariant::Ghost,
            .minHeight = Tokens::sizeControlS * scale,
            .paddingV = 0.0F,
            .paddingH = Tokens::spaceP8 * scale,
            .radius = Style::scaledRadius(Tokens::radiusR8, scale),
            // The keyboard's press; a drag that ends on the chip is not one.
            .onClick =
                [open, drag] {
                  if (!drag->moved) {
                    open();
                  }
                },
        });
        if (!fixed) {
          handle->setCursorShape(CursorShape::Grab);
          Flex* shown = chip.get();
          handle->setOnPress([drag, lanes, shown, held, first, laneIndex, index](
                                 float x, float y, bool pressed
                             ) {
            if (pressed) {
              *drag = Drag{.active = true, .startX = x, .startY = y};
              return;
            }
            if (!std::exchange(drag->active, false) || !drag->moved) {
              return;
            }
            shown->setOpacity(1.0F);
            showMark(*lanes, std::nullopt);
            if (drag->drop) {
              moveBarLaneEntry(*held, first, laneIndex, index, drag->drop->lane, drag->drop->at);
            }
          });
          handle->setOnPointerMotion([drag, lanes, shown, handle, scale](float x, float y) {
            if (!drag->active) {
              return;
            }
            if (!drag->moved && std::hypot(x - drag->startX, y - drag->startY) < Style::dragStartThreshold * scale) {
              return;
            }
            drag->moved = true;
            shown->setOpacity(0.5F);
            float left = 0.0F;
            float top = 0.0F;
            Node::absolutePosition(handle, left, top);
            drag->drop = dropAt(*lanes, left + x, top + y);
            showMark(*lanes, drag->drop);
          });
        }
        // A name longer than its lane ends in "…", so its "×" stays in the lane.
        handle->setMaxWidth(std::max(Tokens::sizeControlS * scale, laneWidth - crossWidth));
        if (!enabled) {
          press->setOpacity(0.5F);
        }
        chip->addChild(std::move(press));
        if (removable) {
          chip->addChild(
              page_rows::iconButton(
                  "close", i18n::tr("settings.bar-page.take-off", "item", name), scale,
                  [set = editor.setOverride, removed = ctx.removed, path, items, index, name] {
                    std::vector<std::string> after = items;
                    after.erase(after.begin() + static_cast<std::ptrdiff_t>(index));
                    if (removed != nullptr) {
                      *removed = BarRemoval{.path = path, .before = items, .after = after, .name = name};
                    }
                    set(path, after);
                  }
              )
          );
        }
        lane.nodes.push_back(chips->addChild(std::move(chip)));
      }

      if (!fixed) {
        lane.add = chips->addChild(
            page_rows::iconButton(
                "add", i18n::tr("settings.entities.widget.add"), scale,
                [open = editor.openWidgetAddPopup, path] {
                  if (open) {
                    open(path);
                  }
                }
            )
        );
      }
      auto mark = ui::row({.fill = colorSpecFromRole(ColorRole::Accent)});
      mark->setParticipatesInLayout(false);
      mark->setSize(Tokens::spaceP4 * 0.5F * scale, Tokens::sizeControlS * scale);
      mark->setVisible(false);
      lane.mark = static_cast<Flex*>(chips->addChild(std::move(mark)));
      column->addChild(std::move(chips));
      panel->addChild(std::move(column));
    }
    stage->addChild(std::move(panel));
    Flex* drawn = static_cast<Flex*>(content.addChild(std::move(stage)));

    if (ctx.removed != nullptr && ctx.removed->has_value() && shownLane(cfg, (*ctx.removed)->path) == (*ctx.removed)->after) {
      const BarRemoval& gone = **ctx.removed;
      auto card = group::card(scale);
      card->addChild(group::row(
          i18n::tr("settings.bar-page.removed", "item", gone.name),
          group::button(
              i18n::tr("settings.changes.undo"), ButtonVariant::Default, scale,
              [set = editor.setOverride, removed = ctx.removed] {
                const BarRemoval back = **removed;
                removed->reset();
                set(back.path, back.before);
              }
          ),
          scale
      ));
      content.addChild(std::move(card));
    }
    return drawn;
  }

} // namespace settings
