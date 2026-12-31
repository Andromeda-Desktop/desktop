#include "shell/auth/cut_ink.h"

#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/image_node.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <memory>
#include <utility>

namespace {

  // The halo of ink that something stands in front of, as ClockView draws it round whole letters.
  constexpr float kHaloReach = 3.5F;
  constexpr float kHaloBlur = 6.0F;

  // Makes each row of `plane` what `line` makes of it, then each column.
  template <typename Line> void eachWay(std::vector<std::uint8_t>& plane, int width, int height, const Line& line) {
    std::vector<std::uint8_t> in(static_cast<std::size_t>(std::max(width, height)));
    std::vector<std::uint8_t> out(in.size());
    const auto pass = [&](int lines, int length, int step, int next) {
      for (int i = 0; i < lines; ++i) {
        std::uint8_t* const at = plane.data() + static_cast<std::ptrdiff_t>(i) * next;
        for (int j = 0; j < length; ++j) {
          in[static_cast<std::size_t>(j)] = at[static_cast<std::ptrdiff_t>(j) * step];
        }
        line(in, out, length);
        for (int j = 0; j < length; ++j) {
          at[static_cast<std::ptrdiff_t>(j) * step] = out[static_cast<std::size_t>(j)];
        }
      }
    };
    pass(height, width, 1, width);
    pass(width, height, width, 1);
  }

} // namespace

GlassCoverage CutInk::padded(const GlassCoverage& mask, float scale) {
  if (mask.alpha.empty()) {
    return mask;
  }
  const int pad = static_cast<int>(std::ceil((kHaloReach + 2.0F * kHaloBlur) * scale));
  const int pixels = pad * mask.pixelWidth / std::max(1, mask.width);
  GlassCoverage out = mask;
  out.x -= pad;
  out.y -= pad;
  out.width += 2 * pad;
  out.height += 2 * pad;
  out.pixelWidth += 2 * pixels;
  out.pixelHeight += 2 * pixels;
  out.alpha.assign(static_cast<std::size_t>(out.pixelWidth) * static_cast<std::size_t>(out.pixelHeight), 0);
  for (int y = 0; y < mask.pixelHeight; ++y) {
    const auto row = mask.alpha.begin() + static_cast<std::ptrdiff_t>(y) * mask.pixelWidth;
    std::copy_n(row, mask.pixelWidth, out.alpha.begin() + static_cast<std::ptrdiff_t>(y + pixels) * out.pixelWidth + pixels);
  }
  return out;
}

std::vector<std::uint8_t> CutInk::haloOf(const GlassCoverage& mask, float scale) {
  std::vector<std::uint8_t> halo = mask.alpha;
  const float pixels = scale * static_cast<float>(mask.pixelWidth) / static_cast<float>(std::max(1, mask.width));
  const int reach = std::max(1, static_cast<int>(std::lround(kHaloReach * pixels)));
  eachWay(halo, mask.pixelWidth, mask.pixelHeight, [reach](const auto& in, auto& out, int length) {
    for (int i = 0; i < length; ++i) {
      const auto from = in.begin() + std::max(0, i - reach);
      out[static_cast<std::size_t>(i)] = *std::max_element(from, in.begin() + std::min(length, i + reach + 1));
    }
  });
  // Two boxes are close to the shadow's bell.
  const int radius = std::max(1, static_cast<int>(std::lround(kHaloBlur * 0.7F * pixels)));
  for (int round = 0; round < 2; ++round) {
    eachWay(halo, mask.pixelWidth, mask.pixelHeight, [radius](const auto& in, auto& out, int length) {
      int sum = 0;
      for (int i = -radius; i < length; ++i) {
        sum += i + radius < length ? in[static_cast<std::size_t>(i + radius)] : 0;
        sum -= i - radius - 1 >= 0 ? in[static_cast<std::size_t>(i - radius - 1)] : 0;
        if (i >= 0) {
          out[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(sum / (2 * radius + 1));
        }
      }
    });
  }
  return halo;
}

CutInk::~CutInk() {
  unload(m_seen);
  unload(m_hidden);
}

void CutInk::unload(Picture& picture) {
  if (picture.texture.valid()) {
    m_renderer->textureManager().unload(picture.texture);
    picture.texture = {};
  }
}

void CutInk::build(Node& parent, AnimationManager* animations) {
  m_animations = animations;
  m_anim = 0;
  for (Picture* picture : {&m_seen, &m_hidden}) {
    unload(*picture);
    picture->node = nullptr;
    if (picture == &m_hidden && animations == nullptr) {
      continue;
    }
    auto image = std::make_unique<ImageNode>();
    image->setPremultiplied(true);
    image->setVisible(false);
    picture->node = static_cast<ImageNode*>(parent.addChild(std::move(image)));
  }
  show(m_whole ? 1.0F : 0.0F);
}

bool CutInk::shown() const { return m_seen.node != nullptr && m_seen.node->visible(); }

void CutInk::show(float share) {
  m_share = std::clamp(share, 0.0F, 1.0F);
  if (m_hidden.node != nullptr) {
    m_hidden.node->setOpacity(m_share);
    m_hidden.node->setVisible(m_hidden.texture.valid() && m_share > 0.0F);
  }
}

void CutInk::setWhole(bool whole) {
  if (std::exchange(m_whole, whole) == whole) {
    return;
  }
  const float to = whole ? 1.0F : 0.0F;
  if (m_animations == nullptr || !shown()) {
    show(to);
    return;
  }
  // As the compositor moves the front of glass (set_glass_mask_front).
  m_anim = m_animations->drive(
      m_anim, m_share, to, Style::spring(whole ? Tokens::springOpen : Tokens::springClose),
      [this](float share) { show(share); }, [this] { m_anim = 0; }, m_seen.node
  );
}

void CutInk::draw(
    Renderer& renderer, const GlassCoverage& padded, const std::vector<std::uint8_t>& halo,
    const std::vector<std::uint8_t>& front, const Ink& ink
) {
  if (m_seen.node == nullptr
      || front.empty()
      || padded.alpha.size() != front.size()
      || (!halo.empty() && halo.size() != front.size())) {
    drop();
    return;
  }
  // The letters' own box, which the gradient runs across as a label's does.
  int left = padded.pixelWidth;
  int right = 0;
  int top = padded.pixelHeight;
  int bottom = 0;
  if (ink.gradientTo) {
    for (int y = 0; y < padded.pixelHeight; ++y) {
      const auto row = padded.alpha.begin() + static_cast<std::ptrdiff_t>(y) * padded.pixelWidth;
      for (int x = 0; x < padded.pixelWidth; ++x) {
        if (row[x] != 0) {
          left = std::min(left, x);
          right = std::max(right, x);
          top = std::min(top, y);
          bottom = std::max(bottom, y);
        }
      }
    }
  }
  const auto across = static_cast<float>(std::max(1, right - left));
  const auto down = static_cast<float>(std::max(1, bottom - top));
  std::vector<std::uint8_t> seen(front.size() * 4);
  std::vector<std::uint8_t> hidden(m_hidden.node != nullptr ? seen.size() : 0);
  std::size_t i = 0;
  for (int y = 0; y < padded.pixelHeight; ++y) {
    for (int x = 0; x < padded.pixelWidth; ++x, ++i) {
      const float letter = static_cast<float>(padded.alpha[i]) / 255.0F;
      const float round = halo.empty() ? 0.0F : static_cast<float>(halo[i]) / 255.0F;
      if (letter == 0.0F && round == 0.0F) {
        continue;
      }
      Color colour = ink.colour;
      if (ink.gradientTo && letter > 0.0F) {
        // How far along the line from corner to corner.
        const float at = (static_cast<float>(x - left) * across + static_cast<float>(y - top) * down)
            / (across * across + down * down);
        colour = lerpColor(ink.colour, *ink.gradientTo, std::clamp(at, 0.0F, 1.0F));
      }
      const auto write = [&](std::vector<std::uint8_t>& pixels, float share) {
        const auto byte = [](float value) { return static_cast<std::uint8_t>(std::lround(value * 255.0F)); };
        const float alpha = colour.a * letter * share;
        // Round the letters, not behind them: a tint is seen through.
        const float dark = ink.halo * round * (1.0F - letter) * share;
        pixels[i * 4] = byte(colour.r * alpha);
        pixels[(i * 4) + 1] = byte(colour.g * alpha);
        pixels[(i * 4) + 2] = byte(colour.b * alpha);
        pixels[(i * 4) + 3] = byte(alpha + dark * (1.0F - alpha));
      };
      const float behind = static_cast<float>(front[i]) / 255.0F;
      write(seen, 1.0F - behind);
      if (!hidden.empty()) {
        write(hidden, behind);
      }
    }
  }
  m_renderer = &renderer;
  put(renderer, m_seen, seen, padded);
  if (m_hidden.node != nullptr) {
    put(renderer, m_hidden, hidden, padded);
  }
  m_seen.node->setVisible(m_seen.texture.valid());
  show(m_share);
}

void CutInk::put(
    Renderer& renderer, Picture& picture, const std::vector<std::uint8_t>& pixels, const GlassCoverage& box
) {
  unload(picture);
  picture.texture = renderer.textureManager().loadFromRgba(pixels.data(), box.pixelWidth, box.pixelHeight);
  picture.node->setTextureId(picture.texture.id);
  picture.node->setTextureSize(picture.texture.width, picture.texture.height);
  picture.node->setPosition(static_cast<float>(box.x), static_cast<float>(box.y));
  picture.node->setSize(static_cast<float>(box.width), static_cast<float>(box.height));
}

void CutInk::drop() {
  for (Picture* picture : {&m_seen, &m_hidden}) {
    unload(*picture);
    if (picture->node != nullptr) {
      picture->node->setVisible(false);
    }
  }
}
