#include "page_extras.h"

#include "app/app_popover.h"
#include "app/app_window.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "picture_node.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/segmented.h"
#include "ui/controls/slider.h"
#include "ui/controls/toggle.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <linux/input-event-codes.h>
#include <numeric>

namespace viewer {

  namespace {
    // The popovers' measures, before the ui scale.
    constexpr float kSide = 232.0F;     // the choices beside the picture
    constexpr float kPicture = 168.0F;  // the widest a page shows
    constexpr float kTall = 238.0F;     // and the highest
    constexpr float kCropPicture = 300.0F;
    constexpr float kCropTall = 380.0F;
    constexpr float kCorner = 12.0F;    // a handle of the crop frame
    constexpr float kLeast = 0.05F;     // of a page's side that a crop leaves
    constexpr float kMargin = 28.0F;    // points between a number and the edges, as the helper puts it
    const float& pad() { return Tokens::spaceP20; }
    const float& gap() { return Tokens::spaceP12; }
    const float& control() { return Tokens::sizeControlM; }

    struct Pattern {
      const char* before; // "" or the key of a word in front
      const char* text;
      char32_t zero;
    };
    constexpr std::array<Pattern, kNumberPatterns> kPatterns{Pattern{"", "{n}", U'0'}, Pattern{"", "{n} / {all}", U'0'}, Pattern{"viewer.pages.word", "{n}", U'0'},
                                   Pattern{"", "{n}", U'०'}, Pattern{"", "{n} / {all}", U'०'}, Pattern{"पृष्ठ", "{n}", U'०'}};
    constexpr std::array<std::uint32_t, 4> kInks{0x7a7a82, 0xc8322b, 0x2f5fd0, 0x2f8f4e};

    std::string patternOf(const Pattern& p) {
      const std::string_view before = p.before;
      return before.empty() ? p.text : (before.starts_with("viewer.") ? i18n::tr(p.before) : std::string(before)) + " " + p.text;
    }

    std::string utf8(char32_t c) {
      if (c < 0x80) {
        return {static_cast<char>(c)};
      }
      return {static_cast<char>(0xE0 | (c >> 12U)), static_cast<char>(0x80 | ((c >> 6U) & 0x3FU)), static_cast<char>(0x80 | (c & 0x3FU))};
    }

    std::string digits(long n, char32_t zero) {
      std::string out;
      for (const char c : std::to_string(n)) {
        out += c >= '0' && c <= '9' ? utf8(zero + static_cast<char32_t>(c - '0')) : std::string(1, c);
      }
      return out;
    }

    std::string written(std::string pattern, char32_t zero, long n, long all) {
      for (const auto& [key, value] : {std::pair<std::string_view, long>{"{n}", n}, {"{all}", all}}) {
        if (const auto at = pattern.find(key); at != std::string::npos) {
          pattern.replace(at, key.size(), digits(value, zero));
        }
      }
      return pattern;
    }

    template <typename T> void put(std::vector<std::uint8_t>& out, T value) {
      static_assert(sizeof(T) == 4);
      const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
      out.insert(out.end(), bytes, bytes + 4);
    }

    void put(std::vector<std::uint8_t>& out, const std::string& text) {
      put(out, static_cast<std::uint32_t>(text.size()));
      out.insert(out.end(), text.begin(), text.end());
    }

    void putPages(std::vector<std::uint8_t>& out, const std::vector<std::size_t>& pages) {
      for (const std::size_t page : pages) {
        put(out, static_cast<std::uint32_t>(page));
      }
    }

    Node* place(Node& on, std::unique_ptr<Node> what, float x, float y) {
      what->setParticipatesInLayout(false);
      what->setPosition(x, y);
      return on.addChild(std::move(what));
    }

    std::unique_ptr<Label> words(std::string text, ColorRole role, float s, FontWeight weight = FontWeight::Normal) {
      return ui::label({.text = std::move(text), .fontSize = Tokens::typeBody.size * s, .fontWeight = weight, .color = colorSpecFromRole(role), .maxLines = 1});
    }
  } // namespace

  std::string numberExample(std::size_t pattern, long n, long all) { return written(patternOf(kPatterns[pattern]), kPatterns[pattern].zero, n, all); }

  std::vector<std::uint8_t> body(const PageNumbers& numbers, const std::vector<std::size_t>& pages) {
    std::vector<std::uint8_t> out;
    put(out, numbers.place);
    put(out, numbers.size);
    put(out, static_cast<std::int32_t>(numbers.first));
    put(out, static_cast<std::uint32_t>(kPatterns[numbers.pattern].zero));
    put(out, patternOf(kPatterns[numbers.pattern]));
    putPages(out, pages);
    return out;
  }

  std::vector<std::uint8_t> body(const PageWatermark& mark, const std::vector<std::size_t>& pages) {
    std::vector<std::uint8_t> out;
    put(out, mark.rgb);
    put(out, mark.strong);
    put(out, std::uint32_t{mark.slanted ? 1U : 0U});
    put(out, mark.words);
    putPages(out, pages);
    return out;
  }

  PageExtras::PageExtras(Host host) : m_host(std::move(host)) { m_words = i18n::tr("viewer.pages.draft"); }

  void PageExtras::open(What what, const Node* anchor) {
    m_what = what;
    m_anchor = anchor;
    const std::size_t chosen = m_host.chosen().size();
    m_all = what != What::Crop || chosen == 0; // numbers and a watermark are for the whole document
    m_crop = {0.0F, 0.0F, 1.0F, 1.0F};
    m_hold.reset();
    m_shown.reset();
    m_picture = {};
    m_host.window->openPopover(anchor, 2.0F * pad() + (what == What::Crop ? kCropPicture : kPicture + pad() + kSide), height(),
                               [this](float s) { return build(s); }, AppPopover::Side::Below, [this, alive = std::weak_ptr<bool>(m_alive)](bool shown) {
                                 if (!alive.expired() && !shown) {
                                   m_sheet = m_layer = nullptr;
                                   m_view = nullptr;
                                   m_do = nullptr;
                                   m_hold.reset();
                                 }
                               });
    askPicture();
    if (what != What::Crop) {
      readStamps();
    }
  }

  // What the document has already is where the choices start.
  void PageExtras::readStamps() {
    preview::HelperClient* helper = m_host.helper();
    if (helper == nullptr) {
      return;
    }
    helper->request({.op = preview::op::Stamps}, [this, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
      if (alive.expired() || reply.msg.op != preview::op::StampsReply) {
        return;
      }
      m_hasNumbers = reply.msg.a > 0;
      m_hasWatermark = reply.msg.b > 0;
      const auto bytes = reply.data != nullptr ? reply.data->bytes() : std::span<const std::uint8_t>{};
      constexpr std::size_t kNumbers = 20;
      constexpr std::size_t kWatermark = 16;
      const std::size_t numbers = reply.msg.a;
      if (m_hasNumbers && numbers >= kNumbers && bytes.size() >= numbers) {
        std::uint32_t zero = 0;
        std::memcpy(&m_place, bytes.data(), 4);
        std::memcpy(&m_size, bytes.data() + 4, 4);
        std::memcpy(&m_first, bytes.data() + 8, 4);
        std::memcpy(&zero, bytes.data() + 12, 4);
        const std::string pattern(reinterpret_cast<const char*>(bytes.data()) + kNumbers, numbers - kNumbers);
        const auto known = std::ranges::find_if(kPatterns, [&](const Pattern& p) { return p.zero == zero && patternOf(p) == pattern; });
        m_pattern = known != kPatterns.end() ? static_cast<std::size_t>(known - kPatterns.begin()) : 0;
        m_place = std::min(m_place, 5U);
      }
      if (m_hasWatermark && reply.msg.b >= kWatermark && bytes.size() >= numbers + reply.msg.b) {
        const std::uint8_t* at = bytes.data() + numbers;
        std::uint32_t slanted = 0;
        std::memcpy(&m_rgb, at, 4);
        std::memcpy(&m_strong, at + 4, 4);
        std::memcpy(&slanted, at + 8, 4);
        m_slanted = slanted == 1;
        m_words.assign(reinterpret_cast<const char*>(at) + kWatermark, reply.msg.b - kWatermark);
      }
      if (m_hasNumbers || m_hasWatermark) {
        rebuild();
      }
    });
  }

  std::vector<std::size_t> PageExtras::pages() const {
    if (!m_all) {
      return m_host.chosen();
    }
    std::vector<std::size_t> all(m_host.count());
    std::iota(all.begin(), all.end(), std::size_t{0});
    if (m_what == What::Numbers && m_skipCover && all.size() > 1) {
      all.erase(all.begin());
    }
    return all;
  }

  std::size_t PageExtras::shownPage() const {
    const std::vector<std::size_t> all = pages();
    return all.empty() ? 0 : all.front();
  }

  float PageExtras::previewWidth() const {
    const PageSize size = m_host.size(shownPage());
    const float w = m_what == What::Crop ? kCropPicture : kPicture;
    const float h = m_what == What::Crop ? kCropTall : kTall;
    return std::min(w, h * size.width / std::max(1.0F, size.height));
  }

  float PageExtras::previewHeight() const {
    const PageSize size = m_host.size(shownPage());
    return previewWidth() * size.height / std::max(1.0F, size.width);
  }

  float PageExtras::height() const {
    const float title = Tokens::typeBody.line + gap();
    if (m_what == What::Crop) {
      const bool some = !m_host.chosen().empty() && m_host.chosen().size() < m_host.count();
      return 2.0F * pad() + title + kCropTall + gap() + control() + gap() + (some ? control() + gap() : 0.0F) + control();
    }
    const std::size_t chosen = m_host.chosen().size();
    const float which = chosen > 0 && chosen < m_host.count() ? control() + gap() : 0.0F;
    // Beside the picture: four rows for numbers or a watermark, which pages, and the buttons.
    return 2.0F * pad() + title + std::max(kTall, 5.0F * control() + 4.0F * gap() + which);
  }

  void PageExtras::askPicture() {
    preview::HelperClient* helper = m_host.helper();
    const std::size_t page = shownPage();
    if (helper == nullptr || m_shown == page) {
      return;
    }
    m_shown = page;
    const float px = m_host.window->uiScale() * m_host.window->pixelScale();
    helper->request({.op = preview::op::Render, .a = static_cast<std::uint32_t>(page), .b = static_cast<std::uint32_t>(std::lround(previewWidth() * px)), .c = 4096},
                    [this, asked = ++m_asked, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
                      const auto& m = reply.msg;
                      // Untrusted sizes: rows must fit the stride and the mapping.
                      if (alive.expired() || asked != m_asked || m.op != preview::op::Page || reply.data == nullptr || m.b == 0 || m.b > 4096 ||
                          m.c > 4096 || m.b > m.d / 4 || static_cast<std::uint64_t>(m.d) * m.c > reply.data->bytes().size()) {
                        return;
                      }
                      m_picture = {.pixels = {}, .width = m.b, .height = m.c};
                      m_picture.pixels.reserve(static_cast<std::size_t>(m.b) * m.c * 4);
                      for (std::uint32_t y = 0; y < m.c; ++y) {
                        const auto row = reply.data->bytes().subspan(static_cast<std::size_t>(y) * m.d, static_cast<std::size_t>(m.b) * 4);
                        m_picture.pixels.insert(m_picture.pixels.end(), row.begin(), row.end());
                      }
                      if (m_view != nullptr) {
                        m_view->show(m_picture.pixels, m.b, m.c);
                        m_host.window->invalidatePopover();
                      }
                    });
  }

  void PageExtras::rebuild() {
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (m_sheet != nullptr) {
        m_host.window->refreshPopover();
      }
    });
  }

  std::unique_ptr<Node> PageExtras::build(float s) {
    auto panel = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .padding = pad() * s, .fillWidth = true, .fillHeight = true});
    panel->addChild(words(i18n::tr(m_what == What::Numbers       ? "viewer.pages.numbers"
                                   : m_what == What::Watermark ? "viewer.pages.watermark"
                                                               : "viewer.pages.crop"),
                          ColorRole::Label1, s, FontWeight::SemiBold));
    if (m_what == What::Crop) {
      auto middle = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .width = kCropPicture * s, .height = kCropTall * s});
      middle->addChild(buildPreview(s));
      panel->addChild(std::move(middle));
      addCrop(*panel, s, kCropPicture * s);
      return panel;
    }
    auto both = ui::row({.align = FlexAlign::Start, .gap = pad() * s, .flexGrow = 1.0F});
    auto left = ui::row({.align = FlexAlign::Start, .justify = FlexJustify::Center, .width = kPicture * s});
    left->addChild(buildPreview(s));
    both->addChild(std::move(left));
    auto side = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .width = kSide * s});
    if (m_what == What::Numbers) {
      addNumbers(*side, s, kSide * s);
    } else {
      addWatermark(*side, s, kSide * s);
    }
    addPages(*side, s, kSide * s);
    addButtons(*side, s, kSide * s);
    both->addChild(std::move(side));
    panel->addChild(std::move(both));
    return panel;
  }

  std::unique_ptr<Node> PageExtras::buildPreview(float s) {
    const float w = previewWidth() * s;
    const float h = previewHeight() * s;
    auto sheet = ui::inputArea({.width = w, .height = h});
    place(*sheet, ui::box({.fill = fixedColorSpec(rgbHex(0xffffff)), .width = w, .height = h}), 0.0F, 0.0F);
    auto view = std::make_unique<PictureNode>(w, h, ImageFit::Stretch);
    if (!m_picture.pixels.empty()) {
      view->show(m_picture.pixels, m_picture.width, m_picture.height);
    }
    m_view = view.get();
    place(*sheet, std::move(view), 0.0F, 0.0F);
    place(*sheet, ui::box({.border = colorSpecFromRole(ColorRole::Separator), .borderWidth = std::max(1.0F, 0.5F * s), .width = w, .height = h}), 0.0F, 0.0F);
    m_layer = place(*sheet, ui::node({.width = w, .height = h, .hitTestVisible = false, .clipChildren = true}), 0.0F, 0.0F);
    m_sheet = sheet.get();
    if (m_what == What::Numbers) {
      // The third of the page that is pressed is where the number goes.
      sheet->setCursorShape(::CursorShape::Pointer);
      sheet->setOnClick([this, w, h](const InputArea::PointerData& d) {
        m_place = static_cast<std::uint32_t>(std::clamp(d.localX / w * 3.0F, 0.0F, 2.0F)) + (d.localY > h / 2.0F ? 3U : 0U);
        overlay();
      });
    } else if (m_what == What::Crop) {
      sheet->setOnPress([this, s, w, h](const InputArea::PointerData& d) {
        if (d.button != BTN_LEFT) {
          return;
        }
        if (!d.pressed) {
          m_hold.reset();
          return;
        }
        const float reach = 1.5F * kCorner * s;
        const auto side = [reach](float at, float low, float high) {
          const float a = std::abs(at - low);
          const float b = std::abs(at - high);
          return std::min(a, b) > reach ? 0 : a <= b ? -1 : 1;
        };
        m_hold = Hold{.x = side(d.localX, m_crop.x0 * w, m_crop.x1 * w), .y = side(d.localY, m_crop.y0 * h, m_crop.y1 * h), .from = m_crop,
                      .atX = d.localX / w, .atY = d.localY / h};
      });
      sheet->setOnMotion([this, w, h](const InputArea::PointerData& d) {
        if (!m_hold) {
          return;
        }
        const float dx = d.localX / w - m_hold->atX;
        const float dy = d.localY / h - m_hold->atY;
        RectF now = m_hold->from;
        if (m_hold->x == 0 && m_hold->y == 0) { // all of the frame
          const float x = std::clamp(dx, -now.x0, 1.0F - now.x1);
          const float y = std::clamp(dy, -now.y0, 1.0F - now.y1);
          now = {now.x0 + x, now.y0 + y, now.x1 + x, now.y1 + y};
        }
        if (m_hold->x < 0) {
          now.x0 = std::clamp(now.x0 + dx, 0.0F, now.x1 - kLeast);
        } else if (m_hold->x > 0) {
          now.x1 = std::clamp(now.x1 + dx, now.x0 + kLeast, 1.0F);
        }
        if (m_hold->y < 0) {
          now.y0 = std::clamp(now.y0 + dy, 0.0F, now.y1 - kLeast);
        } else if (m_hold->y > 0) {
          now.y1 = std::clamp(now.y1 + dy, now.y0 + kLeast, 1.0F);
        }
        m_crop = now;
        overlay();
      });
    }
    overlay();
    return sheet;
  }

  std::string PageExtras::number(std::size_t page) const {
    const Pattern& p = kPatterns[m_pattern];
    const std::vector<std::size_t> all = pages();
    const auto at = std::ranges::find(all, page) - all.begin();
    return written(patternOf(p), p.zero, m_first + static_cast<long>(at), m_first + static_cast<long>(all.size()) - 1);
  }

  void PageExtras::overlay() {
    if (m_layer == nullptr) {
      return;
    }
    while (!m_layer->children().empty()) {
      (void)m_layer->removeChild(m_layer->children().back().get());
    }
    const float w = m_layer->width();
    const float h = m_layer->height();
    const float s = m_host.window->uiScale();
    const PageSize size = m_host.size(shownPage());
    const float scale = w / std::max(1.0F, size.width);
    if (m_what == What::Numbers) {
      const float high = 18.0F * s;
      const float margin = kMargin * scale;
      // The six places; the number stands in the one that is picked, larger than it will be, to be read.
      for (std::uint32_t i = 0; i < 6; ++i) {
        const float x = i % 3 == 0 ? margin : i % 3 == 1 ? w / 2.0F : w - margin;
        const float y = std::clamp(i < 3 ? margin : h - margin, 0.6F * high, h - 0.6F * high);
        if (i != m_place) {
          const float dot = 6.0F * s;
          place(*m_layer, ui::box({.fill = colorSpecFromRole(ColorRole::Accent, 0.35F), .radius = dot / 2.0F, .width = dot, .height = dot}), x - (i % 3 == 0 ? 0.0F : i % 3 == 1 ? dot / 2.0F : dot), y - dot / 2.0F);
          continue;
        }
        auto tag = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s, .fill = colorSpecFromRole(ColorRole::Accent), .radius = high / 2.0F, .height = high},
                           ui::label({.text = number(shownPage()), .fontSize = Tokens::typeCaption.size * s, .fontWeight = FontWeight::SemiBold,
                                      .color = colorSpecFromRole(ColorRole::OnAccent), .maxLines = 1}));
        // Its place follows from its width, known once it is laid out: a row as wide as the page does that.
        auto line = ui::row({.align = FlexAlign::Center, .justify = i % 3 == 0 ? FlexJustify::Start : i % 3 == 1 ? FlexJustify::Center : FlexJustify::End,
                             .width = w - margin, .height = high});
        line->addChild(std::move(tag));
        m_layer->addChild(std::move(line));
        Node* put = m_layer->children().back().get();
        put->setPosition(margin / 2.0F, y - high / 2.0F);
      }
    } else if (m_what == What::Watermark && !m_words.empty()) {
      // As the helper draws it: 72% of the diagonal, or 80% of the width.
      const float angle = m_slanted ? -std::atan2(h, w) : 0.0F;
      const float across = m_slanted ? std::hypot(w, h) * 0.72F : w * 0.8F;
      auto text = ui::label({.text = m_words, .fontSize = 48.0F, .fontWeight = FontWeight::Bold, .color = fixedColorSpec(rgbHex(m_rgb)), .maxLines = 1});
      Label* label = text.get();
      m_host.window->updateInPlace([&](Renderer& renderer) { label->layout(renderer); });
      const float natural = std::max(1.0F, label->width());
      const float font = std::min(48.0F * across / natural, std::min(w, h) * 0.35F);
      label->setFontSize(font);
      m_host.window->updateInPlace([&](Renderer& renderer) { label->layout(renderer); });
      label->setOpacity(m_strong);
      label->setRotation(angle);
      const float tw = label->width();
      const float th = label->height();
      place(*m_layer, std::move(text), (w - tw) / 2.0F, (h - th) / 2.0F);
    } else if (m_what == What::Crop) {
      placeFrame();
    }
    m_host.window->invalidatePopover();
  }

  void PageExtras::placeFrame() {
    const float w = m_layer->width();
    const float h = m_layer->height();
    const float s = m_host.window->uiScale();
    const RectF at{m_crop.x0 * w, m_crop.y0 * h, m_crop.x1 * w, m_crop.y1 * h};
    const auto shade = [&](float x0, float y0, float x1, float y1) {
      if (x1 > x0 && y1 > y0) {
        place(*m_layer, ui::box({.fill = fixedColorSpec(rgba(0.1F, 0.1F, 0.12F, 0.45F)), .width = x1 - x0, .height = y1 - y0}), x0, y0);
      }
    };
    shade(0.0F, 0.0F, w, at.y0);
    shade(0.0F, at.y1, w, h);
    shade(0.0F, at.y0, at.x0, at.y1);
    shade(at.x1, at.y0, w, at.y1);
    const float line = 2.0F * s;
    place(*m_layer, ui::box({.border = colorSpecFromRole(ColorRole::Accent), .borderWidth = line, .width = at.x1 - at.x0, .height = at.y1 - at.y0}), at.x0, at.y0);
    const float dot = kCorner * s;
    for (const float x : {at.x0, (at.x0 + at.x1) / 2.0F, at.x1}) {
      for (const float y : {at.y0, (at.y0 + at.y1) / 2.0F, at.y1}) {
        if (x == (at.x0 + at.x1) / 2.0F && y == (at.y0 + at.y1) / 2.0F) {
          continue;
        }
        place(*m_layer, ui::box({.fill = fixedColorSpec(rgbHex(0xffffff)), .border = colorSpecFromRole(ColorRole::Accent), .borderWidth = line,
                                 .radius = dot / 2.0F, .width = dot, .height = dot}),
              std::clamp(x - dot / 2.0F, 0.0F, w - dot), std::clamp(y - dot / 2.0F, 0.0F, h - dot));
      }
    }
  }

  // Cuts the empty edges of the page in the picture, with a little room round what is on it.
  void PageExtras::fitToWords() {
    const auto w = static_cast<std::size_t>(m_picture.width);
    const auto h = static_cast<std::size_t>(m_picture.height);
    if (m_picture.pixels.size() < w * h * 4 || w == 0 || h == 0) {
      return;
    }
    const std::uint8_t* px = m_picture.pixels.data();
    const std::array<int, 3> paper{px[0], px[1], px[2]};
    std::size_t x0 = w;
    std::size_t x1 = 0;
    std::size_t y0 = h;
    std::size_t y1 = 0;
    for (std::size_t y = 0; y < h; ++y) {
      for (std::size_t x = 0; x < w; ++x) {
        const std::uint8_t* p = px + (y * w + x) * 4;
        if (std::abs(p[0] - paper[0]) + std::abs(p[1] - paper[1]) + std::abs(p[2] - paper[2]) > 40) {
          x0 = std::min(x0, x);
          x1 = std::max(x1, x + 1);
          y0 = std::min(y0, y);
          y1 = std::max(y1, y + 1);
        }
      }
    }
    if (x1 <= x0 || y1 <= y0) {
      return; // an empty page
    }
    const float room = 0.02F;
    const auto part = [](std::size_t v, std::size_t of) { return static_cast<float>(v) / static_cast<float>(of); };
    m_crop = {std::max(0.0F, part(x0, w) - room), std::max(0.0F, part(y0, h) - room), std::min(1.0F, part(x1, w) + room), std::min(1.0F, part(y1, h) + room)};
    overlay();
  }

  void PageExtras::addNumbers(Node& column, float s, float width) {
    const float g = Tokens::spaceP8 * s;
    for (std::size_t line = 0; line < 2; ++line) {
      auto r = ui::row({.align = FlexAlign::Center, .gap = g, .width = width});
      for (std::size_t i = line * 3; i < line * 3 + 3; ++i) {
        const Pattern& p = kPatterns[i];
        r->addChild(ui::button({.text = written(patternOf(p), p.zero, 1, static_cast<long>(m_host.count())), .fontSize = Tokens::typeFootnote.size * s,
                                .selected = i == m_pattern, .variant = ButtonVariant::Tonal, .padding = 0.0F, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                                .width = (width - 2.0F * g) / 3.0F, .height = control() * s, .onClick = [this, i] {
                                  m_pattern = i;
                                  rebuild();
                                }}));
      }
      column.addChild(std::move(r));
    }
    auto from = ui::row({.align = FlexAlign::Center, .width = width, .height = control() * s});
    from->addChild(words(i18n::tr("viewer.pages.start-at"), ColorRole::Label1, s));
    from->addChild(ui::row({.flexGrow = 1.0F}));
    from->addChild(ui::input({.value = std::to_string(m_first), .fontSize = Tokens::typeBody.size * s, .controlHeight = control() * s,
                              .minLayoutWidth = 0.0F, .textAlign = TextAlign::End, .width = 64.0F * s, .onChange = [this](const std::string& text) {
                                int value = 0;
                                const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
                                if (ec == std::errc{} && end == text.data() + text.size() && value >= 0 && value < 1000000) {
                                  m_first = value;
                                  overlay();
                                }
                              }}));
    column.addChild(std::move(from));
    auto cover = ui::row({.align = FlexAlign::Center, .width = width, .height = control() * s});
    cover->addChild(words(i18n::tr("viewer.pages.skip-first"), m_all ? ColorRole::Label1 : ColorRole::Label3, s));
    cover->addChild(ui::row({.flexGrow = 1.0F}));
    cover->addChild(ui::toggle({.checkedImmediate = m_skipCover && m_all, .enabled = m_all && m_host.count() > 1, .scale = s, .onChange = [this](bool on) {
      m_skipCover = on;
      askPicture();
      rebuild();
    }}));
    column.addChild(std::move(cover));
  }

  void PageExtras::addWatermark(Node& column, float s, float width) {
    const float g = Tokens::spaceP8 * s;
    column.addChild(ui::input({.value = m_words, .placeholder = i18n::tr("viewer.pages.words"), .fontSize = Tokens::typeBody.size * s,
                               .controlHeight = control() * s, .width = width,
                               .onChange =
                                   [this](const std::string& text) {
                                     m_words = text.substr(0, 200);
                                     if (m_do != nullptr) {
                                       m_do->setEnabled(!m_words.empty());
                                     }
                                     overlay();
                                   },
                               .onSubmit = [this](const std::string&) { apply(); }, .submitOnFocusLoss = false}));
    auto ready = ui::row({.align = FlexAlign::Center, .gap = g, .width = width});
    for (const char* key : {"viewer.pages.draft", "viewer.pages.copy", "viewer.pages.confidential"}) {
      ready->addChild(ui::button({.text = i18n::tr(key), .fontSize = Tokens::typeFootnote.size * s, .selected = m_words == i18n::tr(key),
                                  .variant = ButtonVariant::Tonal, .paddingH = Tokens::spaceP8 * s, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                                  .height = control() * s, .onClick = [this, key] {
                                    m_words = i18n::tr(key);
                                    rebuild();
                                  }}));
    }
    column.addChild(std::move(ready));
    column.addChild(ui::segmented({.options = std::vector<ui::SegmentedOption>{{.label = i18n::tr("viewer.pages.slanted")}, {.label = i18n::tr("viewer.pages.level")}},
                                   .selectedIndex = m_slanted ? 0U : 1U, .scale = s, .compact = true, .equalSegmentWidths = true, .width = width,
                                   .onChange = [this](std::size_t i) {
                                     m_slanted = i == 0;
                                     overlay();
                                   }}));
    auto inks = ui::row({.align = FlexAlign::Center, .gap = g, .width = width, .height = control() * s});
    const float cell = Tokens::sizeControlS * s;
    const float dot = 16.0F * s;
    for (const std::uint32_t rgb : kInks) {
      auto button = ui::button({.variant = ButtonVariant::Ghost, .radius = cell / 2.0F, .width = cell, .height = cell, .onClick = [this, rgb] {
        m_rgb = rgb;
        rebuild();
      }});
      if (rgb == m_rgb) {
        const float ring = dot + 6.0F * s;
        place(*button, ui::box({.border = colorSpecFromRole(ColorRole::Label1), .borderWidth = 1.5F * s, .radius = ring / 2.0F, .width = ring, .height = ring}),
              (cell - ring) / 2.0F, (cell - ring) / 2.0F);
      }
      place(*button, ui::box({.fill = fixedColorSpec(rgbHex(rgb)), .radius = dot / 2.0F, .width = dot, .height = dot}), (cell - dot) / 2.0F, (cell - dot) / 2.0F);
      inks->addChild(std::move(button));
    }
    inks->addChild(ui::slider({.minValue = 5.0, .maxValue = 80.0, .step = 5.0, .value = static_cast<double>(std::lround(m_strong * 100.0F)),
                               .controlHeight = Tokens::sizeControlS * s, .flexGrow = 1.0F, .onValueChanged = [this](double v) {
                                 m_strong = static_cast<float>(v) / 100.0F;
                                 overlay();
                               }}));
    column.addChild(std::move(inks));
  }

  void PageExtras::addCrop(Node& column, float s, float width) {
    const float g = Tokens::spaceP8 * s;
    auto quick = ui::row({.align = FlexAlign::Center, .gap = g, .width = width});
    const auto add = [&](const char* key, std::function<void()> run) {
      quick->addChild(ui::button({.text = i18n::tr(key), .variant = ButtonVariant::Tonal, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                                  .width = (width - g) / 2.0F, .height = control() * s, .onClick = std::move(run)}));
    };
    add("viewer.pages.fit-words", [this] { fitToWords(); });
    add("viewer.pages.whole", [this] { takeOff(); });
    column.addChild(std::move(quick));
    addPages(column, s, width);
    addButtons(column, s, width);
  }

  void PageExtras::addPages(Node& column, float s, float width) {
    const std::size_t chosen = m_host.chosen().size();
    if (chosen == 0 || chosen == m_host.count()) {
      return;
    }
    column.addChild(ui::segmented({.options = std::vector<ui::SegmentedOption>{{.label = i18n::tr("viewer.copy.all-pages", "count", m_host.count())},
                                                                               {.label = i18n::tr("viewer.pages.chosen", "count", chosen)}},
                                   .selectedIndex = m_all ? 0U : 1U, .scale = s, .compact = true, .equalSegmentWidths = true, .width = width,
                                   .onChange = [this](std::size_t i) {
                                     m_all = i == 0;
                                     askPicture();
                                     rebuild();
                                   }}));
  }

  void PageExtras::addButtons(Node& column, float s, float width) {
    column.addChild(ui::node({.flexGrow = 1.0F}));
    const bool has = m_what == What::Numbers ? m_hasNumbers : m_what == What::Watermark && m_hasWatermark;
    auto row = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * s, .width = width});
    const auto add = [&](Button** out, const char* key, ButtonVariant variant, std::function<void()> run) {
      row->addChild(ui::button({.out = out, .text = i18n::tr(key), .variant = variant, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                                .height = control() * s, .onClick = std::move(run)}));
    };
    if (has) {
      add(nullptr, "viewer.pages.take-off", ButtonVariant::Tonal, [this] { takeOff(); });
    }
    add(&m_do, m_what == What::Crop ? "viewer.pages.crop" : has ? "viewer.pages.change" : "viewer.pages.add", ButtonVariant::Primary, [this] { apply(); });
    m_do->setEnabled(m_what != What::Watermark || !m_words.empty());
    column.addChild(std::move(row));
  }

  void PageExtras::apply() {
    std::vector<std::uint8_t> body;
    preview::HelperMsg msg;
    switch (m_what) {
    case What::Numbers:
      msg.op = preview::op::PagesNumber;
      body = viewer::body(PageNumbers{.pattern = m_pattern, .place = m_place, .size = m_size, .first = m_first}, pages());
      break;
    case What::Watermark:
      if (m_words.empty()) {
        return;
      }
      msg.op = preview::op::PagesWatermark;
      body = viewer::body(PageWatermark{.words = m_words, .rgb = m_rgb, .strong = m_strong, .slanted = m_slanted}, pages());
      break;
    case What::Crop:
      msg.op = preview::op::PagesCrop;
      for (const float v : {m_crop.x0, m_crop.y0, m_crop.x1, m_crop.y1}) {
        put(body, v);
      }
      putPages(body, pages());
      break;
    }
    m_host.window->closePopover();
    if (m_what != What::Crop || m_crop.x0 > 0.0F || m_crop.y0 > 0.0F || m_crop.x1 < 1.0F || m_crop.y1 < 1.0F) {
      m_host.change(msg, std::move(body));
    }
  }

  void PageExtras::takeOff() {
    std::vector<std::uint8_t> body;
    preview::HelperMsg msg{.a = 1};
    if (m_what == What::Crop) {
      msg.op = preview::op::PagesCrop;
      for (const float v : {0.0F, 0.0F, 1.0F, 1.0F}) {
        put(body, v);
      }
      putPages(body, pages());
    } else if (m_what == What::Numbers) {
      msg.op = preview::op::PagesNumber;
      put(body, m_place);
      put(body, m_size);
      put(body, static_cast<std::int32_t>(m_first));
      put(body, std::uint32_t{'0'});
      put(body, std::string("{n}"));
    } else {
      msg.op = preview::op::PagesWatermark;
      put(body, m_rgb);
      put(body, m_strong);
      put(body, std::uint32_t{0});
      put(body, std::string("x"));
    }
    m_host.window->closePopover();
    m_host.change(msg, std::move(body));
  }

} // namespace viewer
