#include "shell/settings/settings_picture.h"

#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "shell/settings/settings_svg_art.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/image.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace settings {

  std::string picture::fill(const Color& c, float alpha) {
    const auto byte = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); };
    return std::format(
        "fill=\"#{:02x}{:02x}{:02x}\" fill-opacity=\"{:.2f}\"", byte(c.r), byte(c.g), byte(c.b), c.a * alpha
    );
  }

  std::string picture::fill(ColorRole role, float alpha) { return fill(colorForRole(role), alpha); }

  std::string picture::rect(const Place& r, float radius, const std::string& paint) {
    return std::format(
        R"(<rect x="{:.1f}" y="{:.1f}" width="{:.1f}" height="{:.1f}" rx="{:.1f}" {}/>)", r.x, r.y, r.w, r.h, radius,
        paint
    );
  }

  std::string picture::paleEdge() {
    if (!isResolvedLightTheme()) {
      return {};
    }
    const Color edge = colorForRole(ColorRole::Label3);
    const auto byte = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); };
    return std::format(
        " stroke=\"#{:02x}{:02x}{:02x}\" stroke-opacity=\"{:.2f}\" stroke-width=\"0.8\"", byte(edge.r), byte(edge.g),
        byte(edge.b), edge.a
    );
  }

  Color picture::glassColor() {
    return isResolvedLightTheme() ? rgba(1.0F, 1.0F, 1.0F, 0.78F) : rgba(0.12F, 0.13F, 0.19F, 0.86F);
  }

  Color picture::paperColor() { return colorForRole(ColorRole::Card); }

  Color picture::sheetColor() {
    return isResolvedLightTheme() ? paperColor() : lerpColor(paperColor(), colorForRole(ColorRole::Label1), 0.16F);
  }

  Color picture::brightColor() { return isResolvedLightTheme() ? rgbHex(0xFFFFFF) : rgbHex(0xD5D9EE); }

  ImageRequest picture::wallpaperRequest(int size) {
    return {.targetSize = size, .mipmap = true, .decode = {.smallCopy = true}};
  }

  void PictureBox::doLayout(Renderer& renderer) {
    Flex::doLayout(renderer);
    layoutParts(renderer);
  }

  void PictureBox::doArrange(Renderer& renderer, const LayoutRect& rect) {
    Flex::doArrange(renderer, rect);
    layoutParts(renderer);
  }

  void PictureBox::layoutParts(Renderer& renderer) {
    for (const auto& child : children()) {
      if (!child->participatesInLayout()) {
        child->layout(renderer);
      }
    }
  }

  Picture::Picture(float width, float unitWidth, float unitHeight, float radius)
      : m_unitWidth(unitWidth), m_unitHeight(unitHeight), m_unitRadius(radius), m_scale(width / unitWidth),
        m_root(std::make_unique<PictureBox>()) {
    const float height = unitHeight * m_scale;
    m_root->setFill(colorSpecFromRole(ColorRole::Fill2));
    m_root->setRadius(radius * m_scale);
    m_root->setClipChildren(true);
    m_root->setSize(width, height);
    m_root->setMinWidth(width);
    m_root->setMinHeight(height);
  }

  void Picture::wallpaper(Renderer* renderer, const std::string& path, const picture::Place& at, float radius) {
    if (renderer == nullptr || path.empty()) {
      return;
    }
    Image* image = nullptr;
    auto node = ui::image({
        .out = &image,
        .fit = ImageFit::Cover,
        .radius = radius * m_scale,
        .width = at.w * m_scale,
        .height = at.h * m_scale,
        .participatesInLayout = false,
    });
    node->setHitTestVisible(false);
    node->setPosition(at.x * m_scale, at.y * m_scale);
    if (image->load(*renderer, path, picture::wallpaperRequest(512)) != ImageLoad::Failed) {
      m_root->addChild(std::move(node));
    }
  }

  void Picture::art(std::function<std::string()> body) {
    m_root->addChild(
        std::make_unique<SvgArt>(
            [body = std::move(body), w = m_unitWidth, h = m_unitHeight, r = m_unitRadius](float, float) {
              // Cut to the picture's own corners: the root's clip is square.
              return std::format(
                  R"(<svg xmlns="http://www.w3.org/2000/svg" width="{0}" height="{1}" viewBox="0 0 {0} {1}">)"
                  R"svg(<clipPath id="p"><rect width="{0}" height="{1}" rx="{2}"/></clipPath><g clip-path="url(#p)">{3}</g></svg>)svg",
                  w, h, r, body()
              );
            },
            m_unitWidth * m_scale, m_unitHeight * m_scale
        )
    );
  }

  void Picture::symbol(std::string_view glyph, float cx, float cy, float size, ColorRole role) {
    auto node = ui::glyph({
        .glyph = std::string(glyph),
        .glyphSize = size * m_scale,
        .color = colorSpecFromRole(role),
        .width = size * m_scale,
        .height = size * m_scale,
        .participatesInLayout = false,
    });
    node->setHitTestVisible(false);
    node->setPosition((cx - size * 0.5F) * m_scale, (cy - size * 0.5F) * m_scale);
    m_root->addChild(std::move(node));
  }

  void Picture::stand(std::unique_ptr<Node> node, float cx, float cy) {
    node->setParticipatesInLayout(false);
    node->setHitTestVisible(false);
    node->setPosition(cx * m_scale - node->width() * 0.5F, cy * m_scale - node->height() * 0.5F);
    m_root->addChild(std::move(node));
  }

  void Picture::part(const picture::Place& at, float radius, std::string_view label, std::function<void()> press) {
    auto button = ui::button({
        .variant = ButtonVariant::Ghost,
        .tooltip = i18n::tr(label),
        .minWidth = at.w * m_scale,
        .minHeight = at.h * m_scale,
        .padding = 0.0F,
        .radius = radius * m_scale,
        .width = at.w * m_scale,
        .height = at.h * m_scale,
        .participatesInLayout = false,
        .onClick = std::move(press),
        .configure = [](Button& part) { part.setTabStop(false); },
    });
    button->setPosition(at.x * m_scale, at.y * m_scale);
    m_root->addChild(std::move(button));
  }

} // namespace settings
