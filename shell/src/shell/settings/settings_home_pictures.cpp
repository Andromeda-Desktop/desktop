#include "shell/settings/settings_home_pictures.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_picture.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <array>
#include <cmath>
#include <format>
#include <string_view>
#include <utility>

namespace settings {
  namespace {

    constexpr const float& kRadius = Tokens::radiusR12;

    using picture::fill;
    using picture::glassColor;
    using picture::paperColor;
    using picture::Place;
    using picture::rect;

    // The picture over a group, whose parts open their pages.
    class HomePicture : public Picture {
    public:
      explicit HomePicture(const HomePictureContext& ctx)
          : Picture(ctx.width, kHomePictureWidth, kHomePictureHeight, kRadius), m_ctx(ctx) {}

      void wallpaper(const Place& at, float radius) { Picture::wallpaper(m_ctx.renderer, m_ctx.wallpaper, at, radius); }
      void part(const Place& at, float radius, std::string_view page) {
        Picture::part(at, radius, "settings.pages." + std::string(page), [open = m_ctx.open, page = std::string(page)] {
          open(page);
        });
      }

    private:
      const HomePictureContext& m_ctx;
    };

    constexpr Place kAll{0.0F, 0.0F, kHomePictureWidth, kHomePictureHeight};

    // The dock with room under it: the picture's edge must not cut it.
    Place dockPlace(DockEdge edge) {
      constexpr float kLong = 104.0F;
      constexpr float kThick = 17.0F;
      constexpr float kMargin = 7.0F;
      switch (edge) {
      case DockEdge::Left:
        return {kMargin, (kHomePictureHeight - kLong) * 0.5F + 4.0F, kThick, kLong};
      case DockEdge::Right:
        return {kHomePictureWidth - kMargin - kThick, (kHomePictureHeight - kLong) * 0.5F + 4.0F, kThick, kLong};
      case DockEdge::Top:
        return {(kHomePictureWidth - kLong) * 0.5F, 17.0F, kLong, kThick};
      default:
        return {(kHomePictureWidth - kLong) * 0.5F, kHomePictureHeight - kMargin - kThick, kLong, kThick};
      }
    }

    std::string windowArt(const Place& at) {
      std::string out = rect(at, 5.0F, fill(glassColor()));
      const Place paper{at.x + 32.0F, at.y + 2.5F, at.w - 34.5F, at.h - 5.0F};
      out += rect(paper, 3.0F, fill(paperColor()));
      for (int i = 0; i < 5; ++i) {
        out += rect(
            {at.x + 6.0F, at.y + 10.0F + static_cast<float>(i) * 9.0F, i % 2 == 0 ? 18.0F : 14.0F, 3.0F}, 1.5F,
            fill(i == 1 ? ColorRole::Accent : ColorRole::Label3)
        );
      }
      const Color folder = rgbHex(0xFFC94D);
      for (int row = 0; row < 2; ++row) {
        for (int column = 0; column < 4; ++column) {
          const float cell = paper.w / 4.0F;
          out += rect(
              {paper.x + cell * (static_cast<float>(column) + 0.5F) - 6.0F,
               paper.y + 12.0F + static_cast<float>(row) * 21.0F, 12.0F, 9.5F},
              2.0F, fill(folder)
          );
        }
      }
      return out;
    }

    std::string lines(const Place& at, std::initializer_list<float> widths) {
      std::string out;
      float y = at.y;
      for (const float width : widths) {
        out += rect({at.x, y, at.w * width, 3.5F}, 1.75F, fill(ColorRole::Fill3));
        y += 9.0F;
      }
      return out;
    }

  } // namespace

  std::unique_ptr<Flex> homeDesktopPicture(const HomePictureContext& ctx) {
    HomePicture picture(ctx);
    const Place dock = dockPlace(ctx.dockEdge);
    const Place window{46.0F, 38.0F, 116.0F, 72.0F};
    picture.wallpaper(kAll, kRadius);
    picture.art([dock, window, dockShown = ctx.dockShown] {
      const std::string glass = fill(glassColor());
      std::string out;
      for (const Place& pill : {Place{4, 4, 32, 8}, Place{70, 4, 68, 8}, Place{164, 4, 40, 8}}) {
        out += rect(pill, 4.0F, glass);
      }
      out += rect({78, 7, 52, 2}, 1.0F, fill(ColorRole::Label2));
      out += windowArt(window);
      if (dockShown) {
        out += rect(dock, 5.0F, glass);
        constexpr std::array<std::uint32_t, 6> kApps{0x5147E5, 0x26262B, 0xF0603D, 0x1F7AE0, 0x1C9A6C, 0x5B5F6B};
        const bool vertical = dock.h > dock.w;
        for (std::size_t i = 0; i < kApps.size(); ++i) {
          const float along = 5.0F + static_cast<float>(i) * 16.2F;
          const Place tile = vertical ? Place{dock.x + 2.75F, dock.y + along, 11.5F, 11.5F}
                                      : Place{dock.x + along, dock.y + 2.75F, 11.5F, 11.5F};
          out += rect(tile, 2.8F, fill(rgbHex(kApps[i])));
        }
      }
      return out;
    });
    // Parts are at least 24 px on screen; the whole picture under them is the look of the desktop.
    picture.part(kAll, kRadius, "wallpaper");
    picture.part(window, 5.0F, "appearance");
    picture.part({0, 0, kHomePictureWidth, 28}, 8.0F, "bar");
    if (ctx.dockShown) {
      picture.part({dock.x - 5, dock.y - 5, dock.w + 10, dock.h + 10}, 8.0F, "desktop-dock");
    }
    return picture.take();
  }

  std::unique_ptr<Flex> homeDevicesPicture(const HomePictureContext& ctx) {
    HomePicture picture(ctx);
    const Place monitor{20.0F, 34.0F, 114.0F, 65.0F};
    const Place laptop{120.0F, 76.0F, 70.0F, 45.0F};
    picture.art([=] {
      const std::string stand = fill(ColorRole::Label3, 0.7F);
      return rect({70, 99, 14, 14}, 0.0F, stand)
          + rect({56, 113, 42, 4}, 2.0F, stand)
          + rect({monitor.x - 3, monitor.y - 3, monitor.w + 6, monitor.h + 6}, 6.0F, fill(rgbHex(0x17181C)))
          + rect(monitor, 3.0F, fill(ColorRole::Accent));
    });
    picture.wallpaper(monitor, 3.0F);
    picture.art([=] {
      return rect({laptop.x - 3, laptop.y - 3, laptop.w + 6, laptop.h + 5}, 5.0F, fill(rgbHex(0x17181C)))
          + rect({laptop.x - 9, laptop.y + laptop.h + 1, laptop.w + 18, 4.5F}, 2.2F,
                 fill(colorForRole(ColorRole::Label3)))
          + rect(laptop, 2.5F, fill(ColorRole::Accent));
    });
    picture.wallpaper(laptop, 2.5F);
    picture.part(kAll, kRadius, "displays");
    return picture.take();
  }

  std::unique_ptr<Flex> homeConnectionsPicture(const HomePictureContext& ctx) {
    HomePicture picture(ctx);
    struct Spot {
      float x;
      float y;
      std::string_view glyph;
      std::string_view page;
    };
    static constexpr std::array<Spot, 4> kSpots{{
        {46.0F, 46.0F, "wifi", "wifi"},
        {162.0F, 46.0F, "bluetooth", "bluetooth"},
        {46.0F, 114.0F, "world", "network"},
        {162.0F, 114.0F, "device-mobile", "phone-printers"},
    }};
    picture.art([] {
      std::string out;
      for (const auto& spot : kSpots) {
        out += std::format(
            R"(<path d="M104 80 {} {}" fill="none" stroke-linecap="round" stroke-width="2.5" {}/>)", spot.x, spot.y,
            [] {
              std::string paint = fill(ColorRole::Label3);
              paint.replace(0, 4, "stroke");
              paint.replace(paint.find("fill-opacity"), 12, "stroke-opacity");
              return paint;
            }()
        );
      }
      for (const auto& spot : kSpots) {
        out += rect({spot.x - 16, spot.y - 16, 32, 32}, 16.0F, fill(paperColor()));
      }
      return out + rect({78, 54, 52, 52}, 15.0F, fill(paperColor()));
    });
    picture.symbol("device-laptop", 104.0F, 80.0F, 26.0F, ColorRole::Label1);
    for (const auto& spot : kSpots) {
      picture.symbol(spot.glyph, spot.x, spot.y, 16.0F, ColorRole::Label1);
      picture.part({spot.x - 16, spot.y - 16, 32, 32}, 16.0F, spot.page);
    }
    return picture.take();
  }

  std::unique_ptr<Flex> homeWindowsPicture(const HomePictureContext& ctx) {
    HomePicture picture(ctx);
    picture.wallpaper(kAll, kRadius);
    picture.art([] {
      const std::string paper = fill(paperColor());
      return rect({-34, 18, 74, 160}, 6.0F, paper)
          + lines({-26, 30, 58, 0}, {0.9F, 0.7F, 0.95F, 0.6F, 0.85F, 0.7F, 0.9F, 0.5F, 0.8F})
          + rect({50, 18, 108, 160}, 6.0F, paper)
          + rect({50, 18, 108, 44}, 6.0F, fill(ColorRole::Accent))
          + rect({50, 52, 108, 10}, 0.0F, fill(ColorRole::Accent))
          + lines({60, 74, 88, 0}, {0.9F, 0.7F, 0.84F, 0.6F, 0.75F, 0.5F, 0.8F})
          + rect({168, 18, 74, 160}, 6.0F, paper)
          + lines({178, 30, 58, 0}, {0.4F, 0.9F, 0.8F, 0.7F, 0.9F, 0.6F, 0.8F, 0.7F, 0.5F});
    });
    picture.part(kAll, kRadius, "windows");
    return picture.take();
  }

  std::unique_ptr<Flex> homeComputerPicture(const HomePictureContext& ctx) {
    HomePicture picture(ctx);
    constexpr float kSize = 68.0F;
    const Place at{(kHomePictureWidth - kSize) * 0.5F, (kHomePictureHeight - kSize) * 0.5F, kSize, kSize};
    const float scale = picture.scale();
    picture.art([at] { return rect(at, kSize * 0.5F, fill(ColorRole::Accent)); });
    bool shown = false;
    if (ctx.renderer != nullptr && !ctx.avatar.empty()) {
      Image* image = nullptr;
      auto node = ui::image({
          .out = &image,
          .fit = ImageFit::Cover,
          .radius = kSize * 0.5F * scale,
          .width = kSize * scale,
          .height = kSize * scale,
          .participatesInLayout = false,
      });
      node->setHitTestVisible(false);
      node->setPosition(at.x * scale, at.y * scale);
      shown = image->load(*ctx.renderer, ctx.avatar, {.targetSize = 192, .mipmap = true}) != ImageLoad::Failed;
      if (shown) {
        picture.root().addChild(std::move(node));
      }
    }
    if (!shown) {
      auto initial = ui::row(
          {.align = FlexAlign::Center,
           .justify = FlexJustify::Center,
           .width = kSize * scale,
           .height = kSize * scale,
           .participatesInLayout = false},
          ui::label({
              .text = ctx.initial,
              .fontSize = 28.0F * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::OnAccent),
          })
      );
      initial->setHitTestVisible(false);
      initial->setPosition(at.x * scale, at.y * scale);
      picture.root().addChild(std::move(initial));
    }
    picture.part(kAll, kRadius, "users-password");
    return picture.take();
  }

} // namespace settings
