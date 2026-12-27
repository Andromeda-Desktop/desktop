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
#include <cmath>
#include <cstring>
#include <format>
#include <linux/input-event-codes.h>
#include <numeric>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace viewer {

  namespace {
    // The popovers' measures, before the ui scale.
    constexpr float kSide = 232.0F;     // the choices beside the picture
    constexpr float kPicture = 168.0F;  // the widest a page shows
    constexpr float kTall = 238.0F;     // and the highest
    constexpr float kLinesSide = 264.0F; // the same for what stands at the edges of the pages
    constexpr float kLinesPicture = 264.0F;
    constexpr float kLinesTall = 372.0F;
    constexpr float kCropPicture = 300.0F;
    constexpr float kCropTall = 380.0F;
    constexpr float kCorner = 12.0F;    // a handle of the crop frame
    constexpr float kLeast = 0.05F;     // of a page's side that a crop leaves
    constexpr float kMargin = 28.0F;    // points between a number and the edges, as the helper puts it
    const float& pad() { return Tokens::spaceP20; }
    const float& gap() { return Tokens::spaceP12; }
    const float& control() { return Tokens::sizeControlM; }

    // Where each kind goes at first, and where when that is taken.
    constexpr std::array<std::uint32_t, 4> kUsual{4, 0, 2, 1};
    constexpr std::array<std::uint32_t, kPlaces> kFree{0, 2, 1, 3, 5, 4};
    constexpr std::array<const char*, kPlaces> kPlaceNames{"viewer.pages.top-left",    "viewer.pages.top-middle",    "viewer.pages.top-right",
                                                           "viewer.pages.bottom-left", "viewer.pages.bottom-middle", "viewer.pages.bottom-right"};
    constexpr std::array<float, 9> kSizes{6.0F, 7.0F, 8.0F, 9.0F, 10.0F, 11.0F, 12.0F, 14.0F, 18.0F};
    constexpr std::array<std::uint32_t, 4> kInks{0x7a7a82, 0xc8322b, 0x2f5fd0, 0x2f8f4e};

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

  std::vector<std::uint8_t> body(const PageNumbers& numbers, std::string_view name, const std::vector<std::size_t>& pages) {
    std::vector<std::uint8_t> out = bytesOf(numbers, name, i18n::tr("viewer.pages.word"));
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
    m_all = what != What::Crop || chosen == 0; // the others are for the whole document
    if (!m_sheetKind) {
      m_sheetKind = usualSheet();
    }
    m_crop = {0.0F, 0.0F, 1.0F, 1.0F};
    m_hold.reset();
    m_shown.reset();
    m_picture = {};
    m_focus = "do";
    const float wide = what == What::Crop ? kCropPicture : what == What::Numbers ? kLinesPicture + pad() + kLinesSide : kPicture + pad() + kSide;
    m_host.window->openPopover(anchor, 2.0F * pad() + wide, height(),
                               [this](float s) { return build(s); }, AppPopover::Side::Below, [this, alive = std::weak_ptr<bool>(m_alive)](bool shown) {
                                 if (!alive.expired() && !shown) {
                                   m_sheet = m_layer = nullptr;
                                   m_view = nullptr;
                                   m_do = nullptr;
                                   m_hold.reset();
                                 }
                               });
    askPicture();
    if (what == What::Numbers || what == What::Watermark) {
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
      constexpr std::size_t kWatermark = 16;
      const std::size_t numbers = reply.msg.a;
      if (m_hasNumbers && bytes.size() >= numbers) {
        m_numbers = numbersFrom(bytes.first(numbers), i18n::tr("viewer.pages.word"));
        m_picked = 0;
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
    if (m_what == What::Size) { // one that changes, when there is one
      const auto other = std::ranges::find_if(all, [this](std::size_t page) { return differs(m_host.size(page), sheet()); });
      return other != all.end() ? *other : all.empty() ? 0 : all.front();
    }
    return all.empty() ? 0 : all.front();
  }

  PageSize PageExtras::sheet() const {
    const std::size_t kind = m_sheetKind.value_or(0);
    if (kind < kSheets.size()) {
      return sizeOf(kSheets[kind]);
    }
    const PageSize first = m_host.size(0);
    return {std::min(first.width, first.height), std::max(first.width, first.height)};
  }

  std::size_t PageExtras::changing() const {
    return static_cast<std::size_t>(std::ranges::count_if(pages(), [this](std::size_t page) { return differs(m_host.size(page), sheet()); }));
  }

  // Of what shows: the page, or the sheet it goes on.
  float PageExtras::previewWidth() const {
    const PageSize page = m_host.size(shownPage());
    const PageSize size = m_what == What::Size ? turnedFor(page, sheet()) : page;
    const float w = m_what == What::Crop ? kCropPicture : m_what == What::Numbers ? kLinesPicture : kPicture;
    const float h = m_what == What::Crop ? kCropTall : m_what == What::Numbers ? kLinesTall : kTall;
    return std::min(w, h * size.width / std::max(1.0F, size.height));
  }

  float PageExtras::previewHeight() const {
    const PageSize page = m_host.size(shownPage());
    const PageSize size = m_what == What::Size ? turnedFor(page, sheet()) : page;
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
    if (m_what == What::Numbers) {
      // The kinds, the place, three rows for the one that is picked, two for all of them, which pages, and the buttons.
      return 2.0F * pad() + title + std::max(kLinesTall, 8.0F * control() + 7.0F * gap() + which);
    }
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
    panel->addChild(words(i18n::tr(m_what == What::Numbers       ? "viewer.pages.lines"
                                   : m_what == What::Watermark ? "viewer.pages.watermark"
                                   : m_what == What::Size      ? "viewer.pages.size"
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
    const bool lines = m_what == What::Numbers;
    const float wide = (lines ? kLinesSide : kSide) * s;
    auto left = ui::row({.align = FlexAlign::Start, .justify = FlexJustify::Center, .width = (lines ? kLinesPicture : kPicture) * s});
    left->addChild(buildPreview(s));
    both->addChild(std::move(left));
    auto side = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .width = wide});
    if (lines) {
      addNumbers(*side, s, wide);
    } else if (m_what == What::Size) {
      addSize(*side, s, wide);
    } else {
      addWatermark(*side, s, wide);
    }
    addPages(*side, s, wide);
    addButtons(*side, s, wide);
    both->addChild(std::move(side));
    panel->addChild(std::move(both));
    return panel;
  }

  std::unique_ptr<Node> PageExtras::buildPreview(float s) {
    const float w = previewWidth() * s;
    const float h = previewHeight() * s;
    auto sheet = ui::inputArea({.width = w, .height = h});
    place(*sheet, ui::box({.fill = fixedColorSpec(rgbHex(0xffffff)), .width = w, .height = h}), 0.0F, 0.0F);
    RectF on{0.0F, 0.0F, w, h};
    if (m_what == What::Size) {
      const PageSize page = m_host.size(shownPage());
      const PageSize whole = this->sheet();
      const float scale = w / std::max(1.0F, turnedFor(page, whole).width);
      on = placeOn(page, whole, m_grow);
      on = {on.x0 * scale, on.y0 * scale, on.x1 * scale, on.y1 * scale};
    }
    auto view = std::make_unique<PictureNode>(on.x1 - on.x0, on.y1 - on.y0, ImageFit::Stretch);
    if (!m_picture.pixels.empty()) {
      view->show(m_picture.pixels, m_picture.width, m_picture.height);
    }
    m_view = view.get();
    place(*sheet, std::move(view), on.x0, on.y0);
    place(*sheet, ui::box({.border = colorSpecFromRole(ColorRole::Separator), .borderWidth = std::max(1.0F, 0.5F * s), .width = w, .height = h}), 0.0F, 0.0F);
    m_layer = place(*sheet, ui::node({.width = w, .height = h, .hitTestVisible = false, .clipChildren = true}), 0.0F, 0.0F);
    m_sheet = sheet.get();
    if (m_what == What::Numbers) {
      // The third of the page that is pressed is where it goes; the arrows do the same.
      sheet->setCursorShape(::CursorShape::Pointer);
      sheet->setOnClick([this, w, h](const InputArea::PointerData& d) {
        pressPlace(shownAt(static_cast<std::uint32_t>(std::clamp(d.localX / w * 3.0F, 0.0F, 2.0F)) + (d.localY > h / 2.0F ? 3U : 0U)));
      });
      sheet->setFocusable(true);
      sheet->setOnKeyDown([this](const InputArea::KeyData& key) {
        switch (key.pressed ? key.sym : 0) {
        case XKB_KEY_Left: movePicked(-1, 0); break;
        case XKB_KEY_Right: movePicked(1, 0); break;
        case XKB_KEY_Up: movePicked(0, -1); break;
        case XKB_KEY_Down: movePicked(0, 1); break;
        case XKB_KEY_Return: apply(); break;
        default: break;
        }
      });
      keepFocus(sheet.get(), "picture");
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

  std::uint32_t PageExtras::shownAt(std::uint32_t place) const {
    // The second page of a sheet has left and right the other way round.
    return m_numbers.sheets && shownPage() % 2 == 1 ? place / 3U * 3U + (2U - place % 3U) : place;
  }

  PageLine* PageExtras::picked() { return m_picked < m_numbers.lines.size() ? &m_numbers.lines[m_picked] : nullptr; }

  bool PageExtras::ready() const {
    if (m_what == What::Watermark) {
      return !m_words.empty();
    }
    if (m_what == What::Size) {
      return changing() > 0;
    }
    return m_what == What::Crop || std::ranges::any_of(m_numbers.lines, [](const PageLine& line) {
             return line.kind != LineKind::Words || line.text.find_first_not_of(' ') != std::string::npos;
           });
  }

  void PageExtras::keepFocus(InputArea* area, std::string_view name) {
    if (area != nullptr && m_focus == name) {
      area->setTabFocusKey(AppPopover::kFocusKey);
    }
  }

  void PageExtras::pick(LineKind kind) {
    auto& lines = m_numbers.lines;
    const auto empty = [](const PageLine& line) { return line.text.find_first_not_of(' ') == std::string::npos; };
    // Of words there can be several: the next press makes others, once these say something.
    const PageLine* now = picked();
    const bool more = kind == LineKind::Words && now != nullptr && now->kind == kind && !empty(*now) && lines.size() < kPlaces;
    const auto known = std::ranges::find_if(lines, [&](const PageLine& line) { return line.kind == kind && (!more || empty(line)); });
    if (known != lines.end()) {
      m_picked = static_cast<std::size_t>(known - lines.begin());
    } else if (lines.size() < kPlaces) {
      const auto taken = [&](std::uint32_t place) { return std::ranges::contains(lines, place, &PageLine::place); };
      std::uint32_t place = kUsual[static_cast<std::size_t>(kind)];
      if (taken(place)) {
        place = *std::ranges::find_if_not(kFree, taken);
      }
      lines.push_back({.kind = kind, .place = place, .text = kind == LineKind::Date ? dateText(0, today()) : std::string()});
      m_picked = lines.size() - 1;
    }
    // Words are typed next.
    m_focus = kind == LineKind::Words && empty(lines[m_picked]) ? "words" : std::format("kind-{}", static_cast<int>(kind));
    rebuild();
  }

  void PageExtras::pressPlace(std::uint32_t place) {
    const auto there = std::ranges::find(m_numbers.lines, place, &PageLine::place);
    if (there != m_numbers.lines.end()) {
      m_picked = static_cast<std::size_t>(there - m_numbers.lines.begin());
    } else if (PageLine* line = picked()) {
      line->place = place;
    } else {
      m_numbers.lines.push_back({.place = place});
      m_picked = m_numbers.lines.size() - 1;
    }
    rebuild();
  }

  // To the next free place that way.
  void PageExtras::movePicked(int x, int y) {
    PageLine* line = picked();
    if (line == nullptr) {
      return;
    }
    const std::uint32_t from = shownAt(line->place);
    int column = static_cast<int>(from % 3U);
    int row = static_cast<int>(from / 3U);
    while (true) {
      column += x;
      row += y;
      if (column < 0 || column > 2 || row < 0 || row > 1) {
        return;
      }
      const std::uint32_t to = shownAt(static_cast<std::uint32_t>(row * 3 + column));
      if (!std::ranges::contains(m_numbers.lines, to, &PageLine::place)) {
        line->place = to;
        m_focus = "picture";
        rebuild();
        return;
      }
    }
  }

  void PageExtras::removePicked() {
    if (picked() != nullptr) {
      m_numbers.lines.erase(m_numbers.lines.begin() + static_cast<std::ptrdiff_t>(m_picked));
      m_picked = 0;
      m_focus = "picture"; // the button is off when nothing is left
      rebuild();
    }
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
      const float edge = margin / 2.0F;
      const std::vector<std::size_t> all = pages();
      const long last = m_numbers.first + static_cast<long>(all.size()) - 1;
      const std::string name = m_host.name();
      const float free = w - 2.0F * edge;
      const float sides = 3.0F * Tokens::spaceP4 * s;
      const float apart = Tokens::spaceP4 * s;
      // The six places; what stands in one is larger there than it will be, to be read.
      for (std::uint32_t row = 0; row < 2; ++row) {
        const float y = std::clamp(row == 0 ? margin : h - margin, 0.6F * high, h - 0.6F * high);
        std::array<std::unique_ptr<Label>, 3> labels;
        std::array<float, 3> wide{};
        std::array<bool, 3> on{};
        for (std::uint32_t i = 0; i < 3; ++i) {
          const auto line = std::ranges::find(m_numbers.lines, shownAt(row * 3 + i), &PageLine::place);
          if (line == m_numbers.lines.end()) {
            const float dot = 6.0F * s;
            const float x = i == 0 ? margin : i == 1 ? (w - dot) / 2.0F : w - margin - dot;
            place(*m_layer, ui::box({.fill = colorSpecFromRole(ColorRole::Accent, 0.35F), .radius = dot / 2.0F, .width = dot, .height = dot}), x, y - dot / 2.0F);
            continue;
          }
          on[i] = static_cast<std::size_t>(line - m_numbers.lines.begin()) == m_picked;
          std::string text = said(*line, m_numbers, m_numbers.first, last, name, i18n::tr("viewer.pages.word"));
          if (text.find_first_not_of(' ') == std::string::npos) {
            text = i18n::tr("viewer.pages.words");
          }
          labels[i] = ui::label({.text = std::move(text), .fontSize = Tokens::typeCaption.size * s, .fontWeight = FontWeight::SemiBold,
                                 .color = on[i] ? colorSpecFromRole(ColorRole::OnAccent) : fixedColorSpec(rgbHex(0x3a3a44)), .maxLines = 1});
          m_host.window->updateInPlace([&](Renderer& renderer) { labels[i]->layout(renderer); });
          wide[i] = labels[i]->width() + sides;
        }
        // Long ones are cut where they would meet; the middle one stays in the middle.
        if (labels[1]) {
          wide[1] = std::min(wide[1], std::max(free - 2.0F * (std::max(wide[0], wide[2]) + (labels[0] || labels[2] ? apart : 0.0F)), free / 3.0F));
          wide[0] = std::min(wide[0], (free - wide[1]) / 2.0F - apart);
          wide[2] = std::min(wide[2], (free - wide[1]) / 2.0F - apart);
        } else {
          const std::array<float, 2> own{wide[0], wide[2]};
          wide[0] = std::min(own[0], std::max(free - own[1] - apart, free / 2.0F - apart));
          wide[2] = std::min(own[1], std::max(free - own[0] - apart, free / 2.0F - apart));
        }
        for (std::size_t i = 0; i < 3; ++i) {
          if (labels[i]) {
            labels[i]->setMaxWidth(wide[i] - sides);
            auto tag = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = on[i] ? colorSpecFromRole(ColorRole::Accent) : fixedColorSpec(rgbHex(0xe4e4ec)),
                                .radius = high / 2.0F, .width = wide[i], .height = high});
            tag->addChild(std::move(labels[i]));
            place(*m_layer, std::move(tag), i == 0 ? edge : i == 1 ? (w - wide[1]) / 2.0F : w - edge - wide[2], y - high / 2.0F);
          }
        }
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
    const float g = Tokens::spaceP4 * s;
    // The kinds; the one that is picked is the one the rows below are for.
    auto kinds = ui::row({.align = FlexAlign::Center, .gap = g, .width = width});
    const PageLine* now = picked();
    for (const auto& [kind, key] : {std::pair{LineKind::Number, "viewer.pages.number"}, {LineKind::Name, "viewer.pages.file-name"},
                                    {LineKind::Date, "viewer.pages.date"}, {LineKind::Words, "viewer.pages.words"}}) {
      const bool there = std::ranges::contains(m_numbers.lines, kind, &PageLine::kind);
      kinds->addChild(ui::button({.text = i18n::tr(key), .fontSize = Tokens::typeFootnote.size * s, .selected = now != nullptr && now->kind == kind,
                                  .variant = there ? ButtonVariant::Tonal : ButtonVariant::Outline, .padding = 0.0F, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                                  .width = (width - 3.0F * g) / 4.0F, .height = control() * s, .onClick = [this, kind] { pick(kind); }}));
      keepFocus(static_cast<Button*>(kinds->children().back().get())->inputArea(), std::format("kind-{}", static_cast<int>(kind)));
    }
    column.addChild(std::move(kinds));

    auto where = ui::row({.align = FlexAlign::Center, .gap = g, .width = width, .height = control() * s});
    where->addChild(words(i18n::tr(now != nullptr ? kPlaceNames[now->place] : "viewer.pages.nothing"), now != nullptr ? ColorRole::Label1 : ColorRole::Label2, s));
    where->addChild(ui::row({.flexGrow = 1.0F}));
    const float cell = Tokens::sizeControlS * s;
    const auto tool = [&](const char* glyph, const char* key, bool can, std::function<void()> run) {
      where->addChild(ui::button({.glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbolInline * s, .enabled = can, .variant = ButtonVariant::Ghost,
                                  .tooltip = i18n::tr(key), .radius = cell / 2.0F, .width = cell, .height = cell, .onClick = [this, key, run = std::move(run)] {
        m_focus = key;
        run();
      }}));
      keepFocus(static_cast<Button*>(where->children().back().get())->inputArea(), key);
    };
    const auto at = std::ranges::lower_bound(kSizes, m_numbers.size);
    tool("minus", "viewer.pages.letters-smaller", at != kSizes.begin(), [this, at] {
      m_numbers.size = *(at - 1);
      rebuild();
    });
    where->addChild(ui::label({.text = i18n::tr("viewer.pages.points", "size", static_cast<int>(std::lround(m_numbers.size))), .fontSize = Tokens::typeFootnote.size * s,
                               .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
    tool("plus", "viewer.pages.letters-larger", at != kSizes.end() && at + 1 != kSizes.end(), [this, at] {
      m_numbers.size = *(at + 1);
      rebuild();
    });
    tool("trash", "viewer.pages.remove", now != nullptr, [this] { removePicked(); });
    column.addChild(std::move(where));

    // As high for each kind, so that nothing below it moves.
    auto choices = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .width = width, .height = (3.0F * control() + 2.0F * gap()) * s});
    addLine(*choices, s, width);
    column.addChild(std::move(choices));

    const auto toggle = [&](const char* key, bool can, bool on, std::function<void(bool)> run) {
      auto row = ui::row({.align = FlexAlign::Center, .width = width, .height = control() * s});
      row->addChild(words(i18n::tr(key), can ? ColorRole::Label1 : ColorRole::Label3, s));
      row->addChild(ui::row({.flexGrow = 1.0F}));
      row->addChild(ui::toggle({.checkedImmediate = on && can, .enabled = can, .scale = s, .onChange = [this, key, run = std::move(run)](bool now) {
        m_focus = key;
        run(now);
      }}));
      keepFocus(static_cast<Toggle*>(row->children().back().get())->focusArea(), key);
      column.addChild(std::move(row));
    };
    toggle("viewer.pages.skip-first", m_all && m_host.count() > 1, m_skipCover, [this](bool on) {
      m_skipCover = on;
      askPicture();
      rebuild();
    });
    const bool sides = std::ranges::any_of(m_numbers.lines, [](const PageLine& line) { return line.place % 3 != 1; });
    toggle("viewer.pages.sheets", sides && m_host.count() > 1, m_numbers.sheets, [this](bool on) {
      m_numbers.sheets = on;
      rebuild();
    });
  }

  void PageExtras::addLine(Node& column, float s, float width) {
    PageLine* line = picked();
    if (line == nullptr) {
      return;
    }
    const float g = Tokens::spaceP8 * s;
    // Ready ways to write it, in rows.
    const auto ways = [&](std::size_t count, std::size_t across, const std::function<std::string(std::size_t)>& text, const std::function<void(std::size_t)>& take) {
      for (std::size_t from = 0; from < count; from += across) {
        auto r = ui::row({.align = FlexAlign::Center, .gap = g, .width = width});
        for (std::size_t i = from; i < std::min(count, from + across); ++i) {
          r->addChild(ui::button({.text = text(i), .fontSize = Tokens::typeFootnote.size * s, .selected = i == line->how, .variant = ButtonVariant::Tonal,
                                  .padding = 0.0F, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                                  .width = (width - static_cast<float>(across - 1) * g) / static_cast<float>(across), .height = control() * s,
                                  .onClick = [this, i, take] {
                                    take(i);
                                    m_focus = std::format("way-{}", i);
                                    rebuild();
                                  }}));
          keepFocus(static_cast<Button*>(r->children().back().get())->inputArea(), std::format("way-{}", i));
        }
        column.addChild(std::move(r));
      }
    };
    switch (line->kind) {
    case LineKind::Number:
      ways(kNumberPatterns, 3, [this](std::size_t i) { return numberExample(i, 1, static_cast<long>(m_host.count()), i18n::tr("viewer.pages.word")); },
           [this](std::size_t i) { picked()->how = i; });
      addStart(column, s, width);
      break;
    case LineKind::Date:
      ways(kDatePatterns, 2, [](std::size_t i) { return dateText(i, today()); }, [this](std::size_t i) {
        picked()->how = i;
        picked()->text = dateText(i, today());
      });
      break;
    case LineKind::Name:
      column.addChild(ui::label({.text = m_host.name(), .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2), .maxWidth = width, .maxLines = 3}));
      break;
    case LineKind::Words: {
      auto input = ui::input({.value = line->text, .placeholder = i18n::tr("viewer.pages.words"), .fontSize = Tokens::typeBody.size * s,
                              .controlHeight = control() * s, .width = width,
                              .onChange = [this](const std::string& text) {
                                if (PageLine* now = picked(); now != nullptr && now->kind == LineKind::Words) {
                                  now->text = text.substr(0, 200);
                                  if (m_do != nullptr) {
                                    m_do->setEnabled(ready());
                                  }
                                  overlay();
                                }
                              },
                              .onSubmit = [this](const std::string&) { apply(); }, .submitOnFocusLoss = false});
      keepFocus(input->inputArea(), "words");
      column.addChild(std::move(input));
      break;
    }
    }
  }

  void PageExtras::addStart(Node& column, float s, float width) {
    auto from = ui::row({.align = FlexAlign::Center, .width = width, .height = control() * s});
    from->addChild(words(i18n::tr("viewer.pages.start-at"), ColorRole::Label1, s));
    from->addChild(ui::row({.flexGrow = 1.0F}));
    from->addChild(ui::input({.value = startText(m_numbers), .placeholder = "AB-0001", .fontSize = Tokens::typeBody.size * s, .controlHeight = control() * s,
                              .minLayoutWidth = 0.0F, .textAlign = TextAlign::End, .width = 136.0F * s, .onChange = [this](const std::string& text) {
                                setStart(m_numbers, text);
                                overlay();
                              },
                              .onSubmit = [this](const std::string&) { apply(); }, .submitOnFocusLoss = false}));
    column.addChild(std::move(from));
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

  void PageExtras::addSize(Node& column, float s, float width) {
    const float g = Tokens::spaceP8 * s;
    constexpr std::size_t kInRow = 3;
    for (std::size_t first = 0; first <= kSheets.size(); first += kInRow) {
      auto row = ui::row({.align = FlexAlign::Center, .gap = g, .width = width});
      for (std::size_t i = first; i < first + kInRow; ++i) {
        row->addChild(ui::button({.text = i < kSheets.size() ? std::string(kSheets[i].name) : i18n::tr("viewer.pages.size-first"), .selected = m_sheetKind == i,
                                  .variant = ButtonVariant::Tonal, .paddingH = Tokens::spaceP4 * s, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                                  .width = (width - 2.0F * g) / 3.0F, .height = control() * s, .onClick = [this, i] {
                                    m_sheetKind = i;
                                    askPicture();
                                    rebuild();
                                  }}));
      }
      column.addChild(std::move(row));
    }
    const std::size_t all = pages().size();
    const std::size_t other = changing();
    const PageSize size = sheet();
    const auto mm = [](float points) { return std::lround(points * 25.4F / 72.0F); };
    auto line = ui::row({.align = FlexAlign::Center, .width = width, .height = control() * s});
    line->addChild(ui::label({.text = i18n::tr("viewer.pages.size-mm", "width", mm(size.width), "height", mm(size.height)), .fontSize = Tokens::typeFootnote.size * s,
                              .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
    line->addChild(ui::node({.flexGrow = 1.0F}));
    line->addChild(ui::label({.text = other == 0 ? i18n::tr("viewer.pages.size-same") : i18n::tr("viewer.pages.size-other", "count", other, "all", all),
                              .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
    column.addChild(std::move(line));
    auto grow = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::SpaceBetween, .width = width, .height = control() * s});
    grow->addChild(words(i18n::tr("viewer.pages.size-grow"), ColorRole::Label1, s));
    grow->addChild(ui::toggle({.checkedImmediate = m_grow, .scale = s, .onChange = [this](bool on) {
                                 m_grow = on;
                                 rebuild();
                               }}));
    column.addChild(std::move(grow));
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
    add(&m_do, m_what == What::Crop ? "viewer.pages.crop" : m_what == What::Size ? "viewer.pages.size-do" : has ? "viewer.pages.change" : "viewer.pages.add", ButtonVariant::Primary, [this] { apply(); });
    m_do->setEnabled(ready());
    keepFocus(m_do->inputArea(), "do");
    column.addChild(std::move(row));
  }

  void PageExtras::apply() {
    if (!ready()) {
      return;
    }
    std::vector<std::uint8_t> body;
    preview::HelperMsg msg;
    switch (m_what) {
    case What::Numbers:
      msg.op = preview::op::PagesNumber;
      body = viewer::body(m_numbers, m_host.name(), pages());
      break;
    case What::Watermark:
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
    case What::Size:
      msg.op = preview::op::PagesSize;
      msg.a = m_grow ? 1 : 0;
      put(body, sheet().width);
      put(body, sheet().height);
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
      body = viewer::body(PageNumbers{}, {}, {});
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
