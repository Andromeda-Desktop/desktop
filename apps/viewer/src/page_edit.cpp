#include "page_edit.h"

#include "app/app_window.h"
#include "app/file_chooser.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "core/text_clipboard.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/texture_manager.h"
#include "render/scene/input_area.h"
#include "render/scene/text_input_client.h"
#include "render/scene/text_input_service.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr float kNear = 3.0F;            // points round a block that still are the block
    constexpr float kEdge = 2.0F;            // points round a patch: letters lean out of their boxes
    constexpr float kHandle = 10.0F;         // px of the squares that size a picture
    constexpr float kLeastPicture = 8.0F;    // points of a side
    constexpr std::uint32_t kMostTile = 2048; // px of a side, as the helper draws them
    constexpr std::chrono::milliseconds kCaretRest{650};

    struct Ink {
      std::uint32_t rgb;
      const char* name;
    };
    constexpr std::array kInks{Ink{0x000000, "black"}, Ink{0x5F6368, "gray"}, Ink{0x1A3A8F, "blue"}, Ink{0xB3261E, "red"},
                               Ink{0x1E6B3A, "green"}, Ink{0xFFFFFF, "white"}};
    // How far apart two colours are, over the three of them.
    int apart(std::uint32_t a, std::uint32_t b) {
      const auto part = [](std::uint32_t rgb, int shift) { return static_cast<int>(rgb >> shift & 0xFF); };
      return std::abs(part(a, 16) - part(b, 16)) + std::abs(part(a, 8) - part(b, 8)) + std::abs(part(a, 0) - part(b, 0));
    }

    std::string_view colorName(std::uint32_t rgb) {
      const auto part = [rgb](int shift) { return static_cast<float>(rgb >> shift & 0xFF) / 255.0F; };
      const float r = part(16), g = part(8), b = part(0);
      const float most = std::max({r, g, b}), least = std::min({r, g, b}), span = most - least;
      if (span < 0.12F) {
        return "gray";
      }
      const float turn = most == r ? (g - b) / span : most == g ? 2.0F + (b - r) / span : 4.0F + (r - g) / span;
      const float hue = 60.0F * (turn < 0.0F ? turn + 6.0F : turn);
      if (hue >= 15.0F && hue < 45.0F && most < 0.7F) {
        return "brown";
      }
      constexpr std::array<std::pair<float, std::string_view>, 9> kHues{{{15.0F, "red"}, {42.0F, "orange"}, {68.0F, "yellow"}, {160.0F, "green"},
                                                                         {195.0F, "teal"}, {255.0F, "blue"}, {290.0F, "purple"}, {340.0F, "pink"},
                                                                         {361.0F, "red"}}};
      return std::ranges::find_if(kHues, [hue](const auto& h) { return hue < h.first; })->second;
    }

    constexpr std::array kSizes{8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 36, 48, 72};
    constexpr std::array kAligns{std::pair{"align-left", "left"}, std::pair{"align-center", "center"}, std::pair{"align-right", "right"},
                                 std::pair{"align-justified", "both"}};

    RectF joined(const RectF& a, const RectF& b) {
      return {std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)};
    }

    RectF grown(const RectF& a, float by) { return {a.x0 - by, a.y0 - by, a.x1 + by, a.y1 + by}; }

    bool holds(const RectF& a, annot::Point p) { return p.x >= a.x0 && p.x <= a.x1 && p.y >= a.y0 && p.y <= a.y1; }

    float areaOf(const RectF& a) { return (a.x1 - a.x0) * (a.y1 - a.y0); }


    std::string utf8(std::uint32_t c) {
      std::string out;
      if (c < 0x80) {
        out.push_back(static_cast<char>(c));
        return out;
      }
      const int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
      out.push_back(static_cast<char>((more == 1 ? 0xC0U : more == 2 ? 0xE0U : 0xF0U) | c >> (6 * more)));
      for (int i = more - 1; i >= 0; --i) {
        out.push_back(static_cast<char>(0x80U | (c >> (6 * i) & 0x3FU)));
      }
      return out;
    }

    // "11", "10.5"
    std::string sizeText(float size) {
      const float tenth = std::round(size * 10.0F) / 10.0F;
      return tenth == std::round(tenth) ? std::format("{:.0f}", tenth) : std::format("{:.1f}", tenth);
    }

    // The first family of a list, which is the one that is used.
    std::string familyOf(const annot::Look& look) { return look.family.substr(0, look.family.find(',')); }
  } // namespace

  // The keys of the open words, those of input methods included.
  class PageEdit::Keys final : public TextInputClient {
  public:
    explicit Keys(PageEdit& edit) : m_edit(edit) {}
    ~Keys() override {
      if (m_service != nullptr) {
        m_service->clearFocusedClient(this);
      }
    }
    Keys(const Keys&) = delete;
    Keys& operator=(const Keys&) = delete;

    [[nodiscard]] TextInputState textInputState() const override {
      TextInputState out;
      if (!m_edit.m_open) {
        return out;
      }
      if (m_edit.m_caret != nullptr) {
        float x = 0.0F;
        float y = 0.0F;
        Node::absolutePosition(m_edit.m_caret, x, y);
        out.cursorRectX = static_cast<std::int32_t>(std::round(x));
        out.cursorRectY = static_cast<std::int32_t>(std::round(y));
        out.cursorRectWidth = 1;
        out.cursorRectHeight = static_cast<std::int32_t>(std::max(1.0F, std::round(m_edit.m_caret->height())));
      }
      out.sendSurroundingText = false;
      return out;
    }

    void textInputApplyEdit(const TextInputEdit& edit) override {
      if (!m_edit.m_open) {
        return;
      }
      PageWords& words = m_edit.m_open->words;
      words.preview({});
      if (edit.hasCommitText && !edit.commitText.empty()) {
        words.insert(edit.commitText);
      }
      if (edit.hasPreedit) {
        words.preview(edit.preeditText);
      }
      m_edit.edited();
    }

    void textInputResetPreedit() override {
      if (m_edit.m_open && m_edit.m_open->words.previewing()) {
        m_edit.m_open->words.preview({});
        m_edit.edited();
      }
    }

    void textInputActivated(TextInputService& service) override { m_service = &service; }
    void textInputDeactivated(TextInputService& service) override {
      if (m_service == &service) {
        m_service = nullptr;
      }
    }

    void tell(TextInputChangeCause cause) {
      if (m_service != nullptr) {
        m_service->notifyClientStateChanged(this, cause);
      }
    }

    InputArea* area = nullptr; // takes the focus; lies on the page of the words

  private:
    PageEdit& m_edit;
    TextInputService* m_service = nullptr;
  };

  PageEdit::PageEdit(Host host) : m_host(std::move(host)), m_keys(std::make_unique<Keys>(*this)) {}

  PageEdit::~PageEdit() {
    m_decoder.cancel();
    for (const auto& patch : m_patches) {
      dropPatch(*patch);
    }
  }

  void PageEdit::start() {
    m_active = true;
    look();
    syncBar();
  }

  void PageEdit::stop() {
    m_active = false;
    finish();
    dropPicture();
    m_waiting.reset();
    leave();
  }

  // What is on the pages.

  void PageEdit::changed() {
    ++m_stamp;
    m_blocks.clear();
    leave();
    if (!m_wanted) {
      dropPicture(); // an undo can have put it elsewhere, or taken it away
    }
  }

  void PageEdit::look() {
    if (!m_active || m_host.changing() || m_open) {
      return; // asked for once that is done
    }
    const auto [first, last] = m_host.visible();
    for (std::size_t page = first; page <= last; ++page) {
      ask(page);
    }
  }

  void PageEdit::ask(std::size_t page) {
    Blocks& blocks = m_blocks[page];
    if (blocks.known || blocks.asked || m_host.helper() == nullptr) {
      return;
    }
    blocks.asked = true;
    m_host.helper()->request({.op = preview::op::Blocks, .a = static_cast<std::uint32_t>(page)},
                             [this, page, stamp = m_stamp, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
      if (alive.expired() || stamp != m_stamp) {
        return;
      }
      Blocks& now = m_blocks[page];
      now = {.known = true, .asked = false, .depth = reply.msg.c, .all = {}, .colors = {}};
      if (reply.msg.op == preview::op::BlocksReply && reply.data != nullptr) {
        constexpr std::size_t kRecord = 24;
        const auto bytes = reply.data->bytes();
        const std::size_t count = std::min<std::size_t>(reply.msg.b, bytes.size() / kRecord);
        now.all.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
          std::memcpy(&now.all[i].box, bytes.data() + i * kRecord, sizeof(RectF));
          std::memcpy(&now.all[i].kind, bytes.data() + i * kRecord + 16, 4);
          std::memcpy(&now.all[i].flags, bytes.data() + i * kRecord + 20, 4);
          now.all[i].box = m_host.fromFile(page, now.all[i].box);
        }
        now.colors.resize(std::min<std::size_t>(reply.msg.d, (bytes.size() - count * kRecord) / 4));
        if (!now.colors.empty()) {
          std::memcpy(now.colors.data(), bytes.data() + count * kRecord, now.colors.size() * 4);
        }
      }
      kLog.debug("page {} has {} blocks", page + 1, now.all.size());
      if (m_wanted && m_wanted->first == page) {
        // The picture that was moved or came in, with its new place in the list.
        const RectF want = std::exchange(m_wanted, std::nullopt)->second;
        float least = 6.0F;
        for (std::size_t i = 0; i < now.all.size(); ++i) {
          const RectF& b = now.all[i].box;
          // Another picture keeps its own shape in the middle of the place of the one before.
          const float middle = std::abs(b.x0 + b.x1 - want.x0 - want.x1) + std::abs(b.y0 + b.y1 - want.y0 - want.y1);
          const float smaller = std::abs(want.x1 - want.x0 - b.x1 + b.x0) + std::abs(want.y1 - want.y0 - b.y1 + b.y0);
          const float off = middle + 0.01F * smaller;
          if (now.all[i].picture() && off < least) {
            least = off;
            m_picture = Picture{.page = page, .block = static_cast<std::uint32_t>(i), .at = b, .box = b};
          }
        }
        if (m_picture) {
          lift();
        }
        paint(page);
        syncBar();
      }
      if (m_waiting && m_waiting->first == page) {
        const annot::Point at = std::exchange(m_waiting, std::nullopt)->second;
        take(page, at);
      }
    });
  }

  std::optional<std::uint32_t> PageEdit::blockAt(std::size_t page, annot::Point at) const {
    const auto it = m_blocks.find(page);
    if (it == m_blocks.end()) {
      return std::nullopt;
    }
    constexpr std::uint32_t kFillsPage = 2;
    constexpr std::uint32_t kHidden = 4; // in part
    constexpr std::uint32_t kSolid = 8;
    std::optional<std::uint32_t> best;
    float least = 0.0F;
    const auto& all = it->second.all;
    const bool solid = std::ranges::any_of(all, [&](const Block& b) {
      return b.picture() && (b.flags & (kFillsPage | kSolid)) == kSolid && holds(b.box, at);
    });
    for (std::size_t i = 0; i < all.size(); ++i) {
      if (all[i].picture() ? (all[i].flags & kFillsPage) != 0 : solid && (all[i].flags & kHidden) != 0) {
        continue;
      }
      // Text over a picture comes before it, and a small block before the one around it.
      const float size = areaOf(all[i].box) * (all[i].picture() ? 1e6F : 1.0F);
      if (holds(grown(all[i].box, kNear), at) && (!best || size < least)) {
        best = static_cast<std::uint32_t>(i);
        least = size;
      }
    }
    return best;
  }

  // The pointer.

  void PageEdit::press(std::size_t page, annot::Point at, bool pressed, std::uint32_t time) {
    if (!pressed) {
      m_selecting = false;
      if (const auto drag = std::exchange(m_drag, std::nullopt); drag && m_picture) {
        const RectF& a = m_picture->at;
        const RectF& b = m_picture->box;
        if (std::abs(a.x0 - b.x0) + std::abs(a.y0 - b.y0) + std::abs(a.x1 - b.x1) + std::abs(a.y1 - b.y1) > 0.5F) {
          placePicture(b);
        }
      }
      return;
    }
    const float zoom = m_host.zoom();
    m_pressCount = m_clicks.press(time, at.x * zoom, at.y * zoom);
    if (m_open && m_open->page == page && holds(grown(m_open->words.places().box, kNear), at)) {
      m_open->words.moveTo(at, false);
      if (m_pressCount == 2) {
        m_open->words.selectWord();
      } else if (m_pressCount == 3) {
        m_open->words.selectLine();
      }
      m_selecting = m_pressCount == 1;
      moved();
      focusKeys();
      return;
    }
    finish();
    if (m_picture && m_picture->page == page) {
      if (const auto handle = handleAt(at)) {
        m_drag = Drag{.kind = *handle, .grab = at};
        return;
      }
    }
    dropPicture();
    if (m_host.changing() || !m_blocks[page].known) {
      m_waiting = {page, at};
      if (!m_host.changing()) {
        ask(page);
      }
      return;
    }
    take(page, at);
  }

  void PageEdit::take(std::size_t page, annot::Point at) {
    const auto block = blockAt(page, at);
    if (!block) {
      return;
    }
    const Block& found = m_blocks[page].all[*block];
    if (!found.picture()) {
      open(page, *block, at, true);
      return;
    }
    m_picture = Picture{.page = page, .block = *block, .at = found.box, .box = found.box};
    m_drag = Drag{.kind = Drag::Kind::Move, .grab = at};
    lift();
    paint(page);
    syncBar();
  }

  void PageEdit::lift() {
    const PageSize size = m_host.size(m_picture->page);
    const RectF page{0.0F, 0.0F, size.width, size.height};
    const RectF& at = m_picture->at;
    const RectF seen{std::max(at.x0, page.x0), std::max(at.y0, page.y0), std::min(at.x1, page.x1), std::min(at.y1, page.y1)};
    const float most = std::max(seen.x1 - seen.x0, seen.y1 - seen.y0);
    if (seen.x1 - seen.x0 < 1.0F || seen.y1 - seen.y0 < 1.0F || seen.x0 != at.x0 || seen.y0 != at.y0 || seen.x1 != at.x1 || seen.y1 != at.y1) {
      return; // it runs off the page: only its frame moves
    }
    const float scale = std::min(m_host.zoom() * m_host.window->pixelScale(), static_cast<float>(kMostTile - 1) / most);
    const auto px = [&](float v) { return static_cast<std::uint32_t>(std::lround(v * scale)); };
    const std::uint32_t w = std::max(1U, px(seen.x1 - seen.x0));
    const std::uint32_t h = std::max(1U, px(seen.y1 - seen.y0));
    m_host.helper()->request({.op = preview::op::RenderTile, .a = m_host.renderPage(m_picture->page), .b = px(size.width), .c = px(seen.x0),
                              .d = px(seen.y0), .e = w << 16U | h},
                             [this, w, h, page = m_picture->page, box = at, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
      const auto& m = reply.msg;
      if (alive.expired() || !m_picture || m_picture->page != page || m_picture->at.x0 != box.x0 || m_picture->at.y0 != box.y0
          || m.op != preview::op::Page || reply.data == nullptr || m.b != w || m.c != h || m.b > m.d / 4
          || static_cast<std::uint64_t>(m.d) * m.c > reply.data->bytes().size()) {
        return;
      }
      m_host.window->updateInPlace([&](Renderer& renderer) {
        const auto bytes = reply.data->bytes();
        const TextureHandle texture = renderer.textureManager().loadFromRaw(bytes.data(), bytes.size(), static_cast<int>(w), static_cast<int>(h),
                                                                            static_cast<int>(m.d), PixmapFormat::BGRA);
        m_picture->look = std::shared_ptr<Piece>(new Piece{.box = box, .texture = texture}, [drop = m_host.drop](Piece* piece) {
          drop(piece->texture);
          delete piece;
        });
      });
    });
  }

  void PageEdit::motion(std::size_t page, annot::Point at) {
    if (m_drag && m_picture && m_picture->page == page) {
      const RectF& a = m_picture->at;
      const float dx = at.x - m_drag->grab.x;
      const float dy = at.y - m_drag->grab.y;
      if (m_drag->kind == Drag::Kind::Move) {
        m_picture->box = {a.x0 + dx, a.y0 + dy, a.x1 + dx, a.y1 + dy};
      } else {
        // Its shape stays; the corner across stays where it is.
        const bool west = m_drag->kind == Drag::Kind::NorthWest || m_drag->kind == Drag::Kind::SouthWest;
        const bool north = m_drag->kind == Drag::Kind::NorthWest || m_drag->kind == Drag::Kind::NorthEast;
        const float w = a.x1 - a.x0;
        const float h = a.y1 - a.y0;
        const float along = std::max(((west ? -dx : dx) + w) / w, ((north ? -dy : dy) + h) / h);
        const float scale = std::max(along, kLeastPicture / std::min(w, h));
        m_picture->box = {west ? a.x1 - w * scale : a.x0, north ? a.y1 - h * scale : a.y0, west ? a.x1 : a.x0 + w * scale,
                          north ? a.y1 : a.y0 + h * scale};
      }
      paint(page);
      m_host.window->invalidate();
      return;
    }
    if (m_selecting && m_open && m_open->page == page) {
      m_open->words.moveTo(at, true);
      moved();
      return;
    }
    if (!m_open && !m_host.changing()) {
      ask(page);
    }
    std::optional<std::pair<std::size_t, std::uint32_t>> now;
    if (const auto block = blockAt(page, at)) {
      now = {page, *block};
    }
    if (now != m_hover) {
      const auto before = std::exchange(m_hover, now);
      if (before && before->first != page) {
        paint(before->first);
      }
      paint(page);
      m_host.window->invalidate();
    }
  }

  void PageEdit::leave() {
    if (const auto before = std::exchange(m_hover, std::nullopt)) {
      paint(before->first);
    }
  }

  CursorShape PageEdit::cursor(std::size_t page, annot::Point at) const {
    if (m_open && m_open->page == page && holds(grown(m_open->words.places().box, kNear), at)) {
      return CursorShape::Text;
    }
    if (m_picture && m_picture->page == page) {
      if (const auto handle = m_drag ? std::optional(m_drag->kind) : handleAt(at)) {
        switch (*handle) {
        case Drag::Kind::Move: return m_drag ? CursorShape::Grabbing : CursorShape::Grab;
        case Drag::Kind::NorthWest:
        case Drag::Kind::SouthEast: return CursorShape::NwseResize;
        case Drag::Kind::NorthEast:
        case Drag::Kind::SouthWest: return CursorShape::NeswResize;
        }
      }
    }
    if (const auto block = blockAt(page, at)) {
      return m_blocks.at(page).all[*block].picture() ? CursorShape::Pointer : CursorShape::Text;
    }
    return CursorShape::Default;
  }

  // The words.

  void PageEdit::convert(std::size_t page, WordPlaces& places) const {
    places.box = m_host.fromFile(page, places.box);
    places.touched = m_host.fromFile(page, places.touched);
    for (CaretStop& stop : places.stops) {
      for (annot::Point* p : {&stop.foot, &stop.head}) {
        const RectF there = m_host.fromFile(page, {p->x, p->y, p->x, p->y});
        *p = {there.x0, there.y0};
      }
    }
  }

  void PageEdit::open(std::size_t page, std::uint32_t block, annot::Point at, bool again) {
    if (m_host.helper() == nullptr) {
      return;
    }
    const std::uint32_t depth = m_blocks[page].depth;
    m_host.helper()->request({.op = preview::op::BlockOpen, .a = static_cast<std::uint32_t>(page), .b = block, .c = depth},
                             [this, page, block, at, again, asked = ++m_asked, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
      if (alive.expired() || asked != m_asked) {
        return;
      }
      std::optional<WordBlock> words;
      if (reply.msg.op == preview::op::BlockReply && reply.data != nullptr) {
        words = readWords(reply.data->bytes());
      }
      if (!words) {
        const std::uint32_t error = reply.msg.op == preview::op::Error ? reply.msg.a : 0;
        kLog.info("block {} on page {} stays shut: {}", block, page + 1, error);
        changed();
        if (again) { // the document is another one by now
          m_waiting = {page, at};
          ask(page);
        } else {
          refuse(error);
        }
        return;
      }
      convert(page, words->places);
      m_open = std::make_shared<Open>();
      m_open->page = page;
      m_open->block = block;
      m_open->words = PageWords(words->pieces, words->align);
      m_open->fonts = std::move(words->fonts);
      for (const WordPiece& piece : words->pieces) {
        if (m_open->fonts.contains(piece.look.font) && !std::ranges::contains(m_open->looks, piece.look.font, &annot::Look::font)) {
          m_open->looks.push_back(piece.look);
        }
      }
      m_open->words.setPlaces(std::move(words->places));
      m_open->good = m_open->words.state();
      m_open->words.moveTo(at, false);
      if (m_pressCount == 2) {
        m_open->words.selectWord();
      } else if (m_pressCount == 3) {
        m_open->words.selectLine();
      }
      m_hover.reset();
      kLog.info("words of page {} opened", page + 1);
      m_host.window->updateInPlace([&](Renderer& renderer) {
        if (page < m_layers.size() && m_layers[page] != nullptr) {
          paint(page);
          m_layers[page]->layout(renderer);
        }
      });
      m_host.reveal(page, m_open->words.places().box);
      follow();
      focusKeys();
      // A press gives the focus to what is under it once this is done.
      DeferredCall::callLaterIfAlive(m_alive, [this] { focusKeys(); });
      syncBar();
    });
  }

  void PageEdit::focusKeys() {
    if (m_open && m_keys->area != nullptr) {
      m_host.window->input().setFocus(m_keys->area);
      blink(true);
    }
  }

  void PageEdit::follow() {
    if (const auto stop = m_open && !m_open->caret ? m_open->words.caretPlace() : std::nullopt) {
      const auto [ax, bx] = std::minmax(stop->foot.x, stop->head.x);
      const auto [ay, by] = std::minmax(stop->foot.y, stop->head.y);
      m_host.reveal(m_open->page, {ax, ay, bx, by});
    }
  }

  void PageEdit::blink(bool rest) {
    m_caretShown = true;
    if (m_caret != nullptr) {
      m_caret->setOpacity(1.0F);
    }
    const auto turns = [this] {
      m_blink.startRepeating(std::chrono::milliseconds(static_cast<int>(Tokens::motionCaretBlinkMs)), [this] {
        m_caretShown = !m_caretShown;
        if (m_caret != nullptr) {
          m_caret->setOpacity(m_caretShown ? 1.0F : 0.0F);
          m_host.window->invalidate();
        }
      });
    };
    if (rest) {
      m_blink.start(kCaretRest, turns);
    } else {
      m_blink.stop();
    }
  }

  void PageEdit::moved() {
    if (!m_open) {
      return;
    }
    m_open->caret.reset();
    paint(m_open->page);
    blink(true);
    follow();
    m_keys->tell(TextInputChangeCause::Other);
    syncBar();
    m_host.window->invalidate();
  }

  void PageEdit::edited() {
    if (!m_open) {
      return;
    }
    m_open->more = true;
    // One is drawn while the next waits: what is typed faster goes together.
    if (!m_open->writing) {
      write(m_open);
    }
    blink(true);
    syncBar();
  }

  void PageEdit::write(const std::shared_ptr<Open>& open) {
    open->writing = true;
    open->more = false;
    const std::size_t caret = open->words.caret();
    auto state = std::make_shared<PageWords::State>(open->words.state());
    const auto next = [this, open] {
      if (open->more) {
        write(open);
      } else if (open->ending) {
        close(open);
      }
    };
    m_host.change({.op = preview::op::BlockWrite}, open->words.body(), std::nullopt,
                  [this, open, caret, state, next](std::span<const std::uint8_t> bytes) {
                    open->writing = false;
                    open->good = std::move(*state);
                    open->made = true;
                    if (auto places = readPlaces(bytes)) {
                      convert(open->page, *places);
                      const RectF now = joined(places->touched, places->box);
                      open->covered = areaOf(open->covered) > 0.0F ? joined(open->covered, now) : now;
                      show(open, std::move(*places), open->more ? std::optional(caret) : std::nullopt);
                    }
                    next();
                  },
                  [this, open, next](std::uint32_t error) {
                    open->writing = false;
                    // What was typed since may fit again.
                    if (!open->more && open->good) {
                      open->words.restore(*open->good);
                      refuse(error);
                      if (open == m_open) {
                        moved();
                      }
                    }
                    next();
                  });
  }

  void PageEdit::refuse(std::uint32_t error) {
    m_host.toast(i18n::tr(error == preview::kRoom      ? "viewer.edit.no-room"
                          : error == preview::kLetters ? "viewer.edit.no-letters"
                                                       : "viewer.edit.refused"));
  }

  // The caret moves when the letters are there, so that both are seen at once.
  void PageEdit::show(const std::shared_ptr<Open>& open, WordPlaces places, std::optional<std::size_t> caret) {
    const PageSize size = m_host.size(open->page);
    const float scale = m_host.zoom() * m_host.window->pixelScale();
    const auto wide = static_cast<std::uint32_t>(std::lround(size.width * scale));
    const auto high = static_cast<std::uint32_t>(std::lround(size.height * scale));
    const RectF area = grown(open->covered, kEdge);
    const auto px = [&](float at, std::uint32_t most) { return static_cast<std::uint32_t>(std::clamp(at * scale, 0.0F, static_cast<float>(most))); };
    const std::uint32_t x0 = px(area.x0, wide);
    const std::uint32_t y0 = px(area.y0, high);
    const std::uint32_t x1 = std::min(wide, px(area.x1, wide) + 1);
    const std::uint32_t y1 = std::min(high, px(area.y1, high) + 1);
    if (x1 <= x0 || y1 <= y0 || m_host.helper() == nullptr) {
      return;
    }
    auto drawn = std::make_shared<Drawn>();
    drawn->places = std::move(places);
    drawn->caret = caret;
    for (std::uint32_t y = y0; y < y1; y += kMostTile) {
      for (std::uint32_t x = x0; x < x1; x += kMostTile) {
        const std::uint32_t w = std::min(kMostTile, x1 - x);
        const std::uint32_t h = std::min(kMostTile, y1 - y);
        const RectF box{static_cast<float>(x) / scale, static_cast<float>(y) / scale, static_cast<float>(x + w) / scale, static_cast<float>(y + h) / scale};
        const bool last = x + w == x1 && y + h == y1;
        m_host.helper()->request({.op = preview::op::RenderTile, .a = m_host.renderPage(open->page), .b = wide, .c = x, .d = y, .e = w << 16U | h},
                                 [this, open, drawn, box, w, h, last, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
          if (alive.expired()) {
            return;
          }
          const auto& m = reply.msg;
          if (m.op == preview::op::Page && reply.data != nullptr && m.b == w && m.c == h && m.b <= m.d / 4
              && static_cast<std::uint64_t>(m.d) * m.c <= reply.data->bytes().size()) {
            drawn->tiles.emplace_back(box, reply);
          }
          if (!last) {
            return;
          }
          if (!open->patch) {
            open->patch = std::make_shared<Patch>();
            open->patch->page = open->page;
            open->patch->ended = open->closed;
            m_patches.push_back(open->patch);
          }
          // Its page can be drawn anew by now, when it ended.
          if (!std::ranges::contains(m_patches, open->patch)) {
            return;
          }
          m_uploads.clear();
          wear(open, drawn);
        });
      }
    }
  }

  void PageEdit::wear(const std::shared_ptr<Open>& open, const std::shared_ptr<Drawn>& drawn) {
    std::vector<Piece> pieces;
    bool worn = false;
    m_host.window->updateInPlace([&](Renderer& renderer) {
      for (const auto& [at, tile] : drawn->tiles) {
        const auto bytes = tile.data->bytes();
        pieces.push_back({.box = at, .texture = renderer.textureManager().loadFromRaw(
                                         bytes.data(), bytes.size(), static_cast<int>(tile.msg.b), static_cast<int>(tile.msg.c),
                                         static_cast<int>(tile.msg.d), PixmapFormat::BGRA)});
        if (!pieces.back().texture.valid()) {
          return;
        }
      }
      // All of it is there: the letters before it go, and the caret moves.
      dropPatch(*open->patch);
      open->patch->pieces = std::move(pieces);
      open->words.setPlaces(std::move(drawn->places));
      open->caret = open->more || open->writing ? drawn->caret : std::nullopt;
      paint(open->page);
      worn = true;
    });
    m_again.stop();
    if (!worn) {
      for (const Piece& piece : pieces) {
        m_host.drop(piece.texture);
      }
      if (m_uploads.failed(0, std::chrono::steady_clock::now())) {
        m_again.start(*m_uploads.wait(std::chrono::steady_clock::now()), [this, open, drawn] {
          if (std::ranges::contains(m_patches, open->patch)) {
            wear(open, drawn);
          }
        });
      }
      return;
    }
    if (open == m_open) {
      follow();
      m_keys->tell(TextInputChangeCause::Other);
    }
    m_host.window->invalidate();
  }

  void PageEdit::finish() {
    m_waiting.reset();
    ++m_asked; // a block that is being opened stays shut
    m_selecting = false;
    if (!m_open) {
      return;
    }
    const auto open = std::exchange(m_open, nullptr);
    if (open->words.previewing()) {
      open->words.preview({});
      open->more = true;
    }
    // A new line that got no words goes again.
    if (open->words.trim()) {
      open->more = true;
    }
    open->ending = true;
    blink(false);
    if (m_keys->area != nullptr) {
      Node* area = std::exchange(m_keys->area, nullptr);
      const std::shared_ptr<Node> gone = area->parent()->removeChild(area);
      m_host.window->input().forgetDetached();
      DeferredCall::callLater([gone] {}); // it can be the caller
    }
    m_caret = nullptr;
    // At once: what comes next, like a save, is to find all of it.
    if (open->more) {
      write(open);
    } else if (!open->writing) {
      close(open);
    }
    paint(open->page);
    syncBar();
    m_host.window->invalidate();
  }

  void PageEdit::close(const std::shared_ptr<Open>& open) {
    open->closed = true;
    if (open->patch) {
      open->patch->ended = true;
    }
    if (open->made) {
      changed();
      m_host.draw(open->page);
      // The next press can come before the page is read again.
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        if (m_waiting && !m_host.changing()) {
          ask(m_waiting->first);
        }
      });
    }
  }

  void PageEdit::settled() {
    std::vector<std::shared_ptr<Patch>> gone;
    std::erase_if(m_patches, [&](const std::shared_ptr<Patch>& patch) {
      if (patch->ended) {
        gone.push_back(patch);
      }
      return patch->ended;
    });
    for (const auto& patch : gone) {
      dropPatch(*patch);
      paint(patch->page);
    }
    if (!gone.empty()) {
      m_host.window->invalidate();
    }
    look();
  }

  bool PageEdit::undo() {
    if (!m_open || !m_open->words.undo()) {
      return false;
    }
    edited();
    return true;
  }

  bool PageEdit::redo() {
    if (!m_open) {
      return false;
    }
    if (m_open->words.redo()) {
      edited();
    }
    return true;
  }

  // The keys.

  void PageEdit::copy() {
    if (TextClipboard* clipboard = Input::textClipboard(); clipboard != nullptr && m_open && m_open->words.selected()) {
      clipboard->setClipboardText(m_open->words.selectedText());
    }
  }

  void PageEdit::key(std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers, bool preedit) {
    if (!m_open) {
      return;
    }
    PageWords& words = m_open->words;
    using Step = PageWords::Step;
    const bool ctrl = (modifiers & KeyMod::Ctrl) != 0;
    const bool shift = (modifiers & KeyMod::Shift) != 0;
    if (preedit) {
      words.preview(utf32 != 0 ? utf8(utf32) : std::string{});
      edited();
      return;
    }
    if (words.previewing()) {
      words.preview({});
    }
    if (ctrl && (modifiers & KeyMod::Alt) == 0) {
      switch (xkb_keysym_to_lower(sym)) {
      case XKB_KEY_a:
        words.selectAll();
        moved();
        return;
      case XKB_KEY_c:
      case XKB_KEY_Insert:
        copy();
        return;
      case XKB_KEY_x:
        if (words.selected()) {
          copy();
          words.erase(true, Step::Letter);
          edited();
        }
        return;
      case XKB_KEY_v:
        if (TextClipboard* clipboard = Input::textClipboard()) {
          clipboard->requestClipboardText([this, open = m_open, alive = std::weak_ptr<bool>(m_alive)](const std::optional<std::string>& text) {
            if (!alive.expired() && open == m_open && text && !text->empty()) {
              open->words.insert(*text);
              edited();
            }
          });
        }
        return;
      case XKB_KEY_z:
        shift ? redo() : m_open->words.canUndo() && undo();
        return;
      case XKB_KEY_y:
        redo();
        return;
      case XKB_KEY_b:
        style([on = !words.look().bold](annot::Look& look, bool&) { look.bold = on; });
        return;
      case XKB_KEY_i:
        style([on = !words.look().italic](annot::Look& look, bool&) { look.italic = on; });
        return;
      case XKB_KEY_u:
        style([on = !words.under()](annot::Look&, bool& under) { under = on; });
        return;
      default:
        break;
      }
    }
    switch (sym) {
    case XKB_KEY_Escape:
    case XKB_KEY_Tab:
    case XKB_KEY_ISO_Left_Tab:
      finish();
      return;
    case XKB_KEY_Left:
    case XKB_KEY_KP_Left:
    case XKB_KEY_Right:
    case XKB_KEY_KP_Right:
      words.move(sym == XKB_KEY_Left || sym == XKB_KEY_KP_Left, ctrl ? Step::Word : Step::Letter, shift);
      moved();
      return;
    case XKB_KEY_Up:
    case XKB_KEY_KP_Up:
    case XKB_KEY_Down:
    case XKB_KEY_KP_Down:
      words.moveLine(sym == XKB_KEY_Up || sym == XKB_KEY_KP_Up, shift);
      moved();
      return;
    case XKB_KEY_Home:
    case XKB_KEY_KP_Home:
    case XKB_KEY_End:
    case XKB_KEY_KP_End:
      words.move(sym == XKB_KEY_Home || sym == XKB_KEY_KP_Home, ctrl ? Step::All : Step::Line, shift);
      moved();
      return;
    case XKB_KEY_BackSpace:
    case XKB_KEY_Delete:
    case XKB_KEY_KP_Delete:
      words.erase(sym == XKB_KEY_BackSpace, ctrl ? Step::Word : Step::Letter);
      edited();
      return;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
      // In a list the next line is another item; with Shift it stays in this one.
      words.insert(shift ? "\u2028" : "\n");
      edited();
      return;
    default:
      break;
    }
    if (utf32 >= 0x20 && utf32 != 0x7F && !ctrl && (modifiers & KeyMod::Alt) == 0) {
      words.insert(utf8(utf32));
      edited();
    }
  }

  bool PageEdit::onKey(const KeyboardEvent& event) {
    if (!m_picture) {
      return false;
    }
    const float step = (event.modifiers & KeyMod::Shift) != 0 ? 10.0F : 1.0F;
    const auto by = [&](float x, float y) {
      const RectF& a = m_picture->box;
      placePicture({a.x0 + x, a.y0 + y, a.x1 + x, a.y1 + y});
      return true;
    };
    switch (event.sym) {
    case XKB_KEY_Escape:
      dropPicture();
      return true;
    case XKB_KEY_BackSpace:
    case XKB_KEY_Delete:
      remove();
      return true;
    case XKB_KEY_Left: return by(-step, 0.0F);
    case XKB_KEY_Right: return by(step, 0.0F);
    case XKB_KEY_Up: return by(0.0F, -step);
    case XKB_KEY_Down: return by(0.0F, step);
    default: return false;
    }
  }

  // Pictures.

  std::optional<PageEdit::Drag::Kind> PageEdit::handleAt(annot::Point at) const {
    const RectF& b = m_picture->box;
    const float near = kHandle * m_host.window->uiScale() / m_host.zoom();
    const auto on = [&](float x, float y) { return std::abs(at.x - x) <= near && std::abs(at.y - y) <= near; };
    if (on(b.x0, b.y0)) {
      return Drag::Kind::NorthWest;
    }
    if (on(b.x1, b.y0)) {
      return Drag::Kind::NorthEast;
    }
    if (on(b.x0, b.y1)) {
      return Drag::Kind::SouthWest;
    }
    if (on(b.x1, b.y1)) {
      return Drag::Kind::SouthEast;
    }
    return holds(b, at) ? std::optional(Drag::Kind::Move) : std::nullopt;
  }

  void PageEdit::dropPicture() {
    m_drag.reset();
    m_wanted.reset();
    if (const auto was = std::exchange(m_picture, std::nullopt)) {
      paint(was->page);
      syncBar();
      m_host.window->invalidate();
    }
  }

  void PageEdit::placePicture(const RectF& box) {
    if (m_host.changing()) {
      m_picture->box = m_picture->at; // the one before is not in yet
      return;
    }
    m_picture->at = m_picture->box = box;
    const std::size_t page = m_picture->page;
    m_wanted = {page, box};
    paint(page);
    m_host.change({.op = preview::op::PicturePlace, .a = static_cast<std::uint32_t>(page), .b = m_picture->block, .c = m_blocks[page].depth}, {},
                  m_host.toFile(page, box), nullptr, [this, page](std::uint32_t error) {
                    dropPicture();
                    ask(page);
                    refuse(error);
                  });
  }

  void PageEdit::choosePicture(const char* title, std::function<void(std::vector<std::uint8_t> body, float shape)> then) {
    desk::FileChooser* chooser = m_host.chooser();
    if (chooser == nullptr) {
      return;
    }
    m_host.window->exportHandle([this, chooser, title, then = std::move(then), alive = std::weak_ptr<bool>(m_alive)](const std::string& parent) {
      if (alive.expired()) {
        return;
      }
      chooser->openFile(parent, i18n::tr(title), [this, alive, then](const std::optional<std::filesystem::path>& path) {
        if (alive.expired() || !path) {
          return;
        }
        constexpr std::uint32_t kLargest = 4096; // px of a side
        m_decoder.request(path->string(), kLargest, kLargest, [this, then](const preview::Pixels& pixels) {
          const std::size_t row = static_cast<std::size_t>(pixels.width) * 4;
          if (pixels.width == 0 || pixels.height == 0 || pixels.stride < row
              || pixels.bytes.size() < static_cast<std::size_t>(pixels.stride) * (pixels.height - 1) + row) {
            m_host.toast(i18n::tr("viewer.edit.no-picture"));
            return;
          }
          std::vector<std::uint8_t> body(8 + row * pixels.height);
          std::memcpy(body.data(), &pixels.width, 4);
          std::memcpy(body.data() + 4, &pixels.height, 4);
          std::uint8_t* out = body.data() + 8;
          for (std::uint32_t y = 0; y < pixels.height; ++y) {
            const std::uint8_t* in = pixels.bytes.data() + static_cast<std::size_t>(y) * pixels.stride;
            for (std::uint32_t x = 0; x < pixels.width; ++x, in += 4, out += 4) {
              const auto mixed = [&](int i) { return static_cast<std::uint8_t>((in[i] * in[3] + 127) / 255); };
              out[0] = mixed(2);
              out[1] = mixed(1);
              out[2] = mixed(0);
              out[3] = in[3];
            }
          }
          then(std::move(body), static_cast<float>(pixels.width) / static_cast<float>(pixels.height));
        });
      });
    });
  }

  void PageEdit::swapPicture() {
    choosePicture("viewer.edit.replace", [this](std::vector<std::uint8_t> body, float) {
      if (!m_picture) {
        return;
      }
      const std::size_t page = m_picture->page;
      m_wanted = {page, m_picture->at};
      m_host.change({.op = preview::op::PictureSwap, .a = static_cast<std::uint32_t>(page), .b = m_picture->block, .c = m_blocks[page].depth},
                    std::move(body), std::nullopt, nullptr, [this](std::uint32_t error) { refuse(error); });
    });
  }

  void PageEdit::addPicture() {
    choosePicture("viewer.edit.add-picture", [this](std::vector<std::uint8_t> body, float shape) {
      // Into the middle of what shows of the page that shows most.
      const float zoom = m_host.zoom();
      const float windowHeight = m_host.window->contentSize().second;
      float most = 0.0F;
      float middle = 0.0F;
      std::size_t page = 0;
      const auto [first, last] = m_host.visible();
      for (std::size_t i = first; i <= last; ++i) {
        const Node* sheet = m_host.sheet(i);
        if (sheet == nullptr || !m_blocks.contains(i)) {
          continue;
        }
        float x = 0.0F;
        float y = 0.0F;
        Node::absolutePosition(sheet, x, y);
        const float top = std::max(0.0F, -y) / zoom;
        const float bottom = std::min(m_host.size(i).height, (windowHeight - y) / zoom);
        if (bottom - top > most) {
          most = bottom - top;
          middle = (top + bottom) / 2.0F;
          page = i;
        }
      }
      if (most <= 0.0F) {
        return;
      }
      constexpr float kPart = 0.4F; // of the page
      const PageSize size = m_host.size(page);
      float width = size.width * kPart;
      float height = size.height * kPart;
      if (width / height > shape) {
        width = height * shape;
      } else {
        height = width / shape;
      }
      middle = std::clamp(middle, height / 2.0F, size.height - height / 2.0F);
      const RectF box{(size.width - width) / 2.0F, middle - height / 2.0F, (size.width + width) / 2.0F, middle + height / 2.0F};
      finish();
      dropPicture();
      m_wanted = {page, box};
      const RectF into = m_host.toFile(page, box);
      const auto* bytes = reinterpret_cast<const std::uint8_t*>(&into);
      body.insert(body.begin(), bytes, bytes + sizeof into);
      m_host.change({.op = preview::op::PictureAdd, .a = static_cast<std::uint32_t>(page), .c = m_blocks[page].depth}, std::move(body),
                    std::nullopt, nullptr, [this](std::uint32_t error) { refuse(error); });
      m_host.reveal(page, box);
    });
  }

  void PageEdit::remove() {
    const auto refused = [this](std::uint32_t error) { refuse(error); };
    if (m_open) {
      const auto open = m_open;
      open->more = false;
      m_host.change({.op = preview::op::BlockRemove, .a = static_cast<std::uint32_t>(open->page), .b = open->block, .c = UINT32_MAX}, {},
                    std::nullopt, nullptr, refused);
      open->words.preview({});
      finish();
    } else if (m_picture && !m_host.changing()) {
      const Picture was = *m_picture;
      dropPicture();
      m_host.change({.op = preview::op::BlockRemove, .a = static_cast<std::uint32_t>(was.page), .b = was.block, .c = m_blocks[was.page].depth}, {},
                    std::nullopt, nullptr, refused);
    }
  }

  // What lies on the pages.

  void PageEdit::build(std::size_t page, Node& sheet) {
    if (m_layers.size() <= page) {
      m_layers.resize(page + 1, nullptr);
    }
    auto layer = ui::node({.participatesInLayout = false});
    layer->setFrameSize(sheet.width(), sheet.height());
    m_layers[page] = sheet.addChild(std::move(layer));
    paint(page);
    if (m_open && m_open->page == page) {
      DeferredCall::callLaterIfAlive(m_alive, [this] { focusKeys(); });
    }
  }

  void PageEdit::forget() {
    m_layers.clear();
    m_caret = nullptr;
    m_keys->area = nullptr;
    m_drag.reset();
    m_selecting = false;
    forgetBar();
  }

  void PageEdit::forgetBar() { m_fontButton = m_sizeButton = m_colorButton = m_alignButton = nullptr; }

  void PageEdit::dropPatch(const Patch& patch) {
    for (const Piece& piece : patch.pieces) {
      if (piece.texture.valid()) {
        m_host.drop(piece.texture);
      }
    }
  }

  RectF PageEdit::frame(const RectF& box) const {
    const float zoom = m_host.zoom();
    const float s = m_host.window->uiScale();
    return grown({box.x0 * zoom, box.y0 * zoom, box.x1 * zoom, box.y1 * zoom}, 4.0F * s);
  }

  void PageEdit::paint(std::size_t page) {
    if (page >= m_layers.size() || m_layers[page] == nullptr) {
      return;
    }
    Node* layer = m_layers[page];
    const bool here = m_open && m_open->page == page;
    // The area with the focus stays; the rest is made anew.
    std::vector<std::shared_ptr<Node>> old;
    for (std::size_t i = layer->children().size(); i-- > 0;) {
      Node* child = layer->children()[i].get();
      if (child != m_keys->area) {
        old.push_back(layer->removeChild(child));
      }
    }
    const float zoom = m_host.zoom();
    const float s = m_host.window->uiScale();
    const auto place = [&](std::unique_ptr<Node> node, const RectF& box) {
      node->setParticipatesInLayout(false);
      node->setPosition(box.x0, box.y0);
      node->setSize(box.x1 - box.x0, box.y1 - box.y0);
      return layer->addChild(std::move(node));
    };
    m_host.window->updateInPlace([&](Renderer& renderer) {
      for (const auto& patch : m_patches) {
        for (const Piece& piece : patch->page == page ? patch->pieces : std::vector<Piece>{}) {
          auto image = ui::image({.fit = ImageFit::Stretch, .width = (piece.box.x1 - piece.box.x0) * zoom, .height = (piece.box.y1 - piece.box.y0) * zoom});
          if (piece.texture.generation == renderer.textureManager().generation()) { // else it went with its GL context
            image->setExternalTexture(renderer, piece.texture);
          }
          place(std::move(image), {piece.box.x0 * zoom, piece.box.y0 * zoom, piece.box.x1 * zoom, piece.box.y1 * zoom});
        }
      }
    });
    const auto outline = [&](const RectF& box, float opacity, float width) {
      place(ui::box({.border = colorSpecFromRole(ColorRole::Accent), .borderWidth = width, .radius = 5.0F * s, .opacity = opacity}), box);
    };
    if (m_hover && m_hover->first == page && !(m_picture && m_picture->page == page && m_picture->block == m_hover->second)) {
      const auto it = m_blocks.find(page);
      if (it != m_blocks.end() && m_hover->second < it->second.all.size()) {
        const RectF box = frame(it->second.all[m_hover->second].box);
        if (!here || !holds(box, {m_open->words.places().box.x0 * zoom, m_open->words.places().box.y0 * zoom})) {
          outline(box, 0.45F, std::max(1.0F, s));
        }
      }
    }
    if (here) {
      const PageWords& words = m_open->words;
      outline(frame(words.places().box), 1.0F, 1.5F * s);
      if (!m_open->caret) {
        for (const RectF& r : words.selection()) {
          place(ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .radius = 2.0F * s, .opacity = 0.28F}),
                {r.x0 * zoom, r.y0 * zoom, r.x1 * zoom, r.y1 * zoom});
        }
      }
      m_caret = nullptr;
      if (const auto stop = m_open->caret ? words.placeOf(*m_open->caret) : words.caretPlace()) {
        const float wide = std::max(1.0F, std::round(1.5F * s));
        const std::pair<float, float> across = std::minmax(stop->foot.x * zoom, stop->head.x * zoom);
        const std::pair<float, float> down = std::minmax(stop->foot.y * zoom, stop->head.y * zoom);
        const RectF box{std::round(across.first), std::round(down.first), std::round(std::max(across.second, across.first + wide)),
                        std::round(std::max(down.second, down.first + wide))};
        m_caret = static_cast<Box*>(place(ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .opacity = m_caretShown ? 1.0F : 0.0F}), box));
      }
      if (m_keys->area == nullptr) {
        auto area = ui::inputArea({.focusable = true, .textInputClient = m_keys.get(), .hitTestVisible = false});
        area->setOnKeyDown([this](const InputArea::KeyData& k) { key(k.sym, k.utf32, k.modifiers, k.preedit); });
        area->setCapturesTab(true);
        area->setOnFocusLoss([this] { blink(false); });
        m_keys->area = area.get();
        place(std::move(area), {0.0F, 0.0F, 1.0F, 1.0F});
      }
    }
    if (m_picture && m_picture->page == page) {
      const RectF& b = m_picture->box;
      const RectF box{b.x0 * zoom, b.y0 * zoom, b.x1 * zoom, b.y1 * zoom};
      const bool away = std::abs(b.x0 - m_picture->at.x0) + std::abs(b.y0 - m_picture->at.y0) + std::abs(b.x1 - m_picture->at.x1) > 0.01F;
      if (m_picture->look && (away || m_wanted)) {
        m_host.window->updateInPlace([&](Renderer& renderer) {
          auto image = ui::image({.fit = ImageFit::Stretch, .opacity = m_drag ? 0.85F : 1.0F});
          image->setExternalTexture(renderer, m_picture->look->texture);
          place(std::move(image), box);
        });
      }
      place(ui::box({.border = colorSpecFromRole(ColorRole::Accent), .borderWidth = 1.5F * s}), box);
      const float half = kHandle * s / 2.0F;
      for (const auto& [x, y] : {std::pair{box.x0, box.y0}, std::pair{box.x1, box.y0}, std::pair{box.x0, box.y1}, std::pair{box.x1, box.y1}}) {
        place(ui::box({.fill = fixedColorSpec(rgbHex(0xFFFFFF)), .border = colorSpecFromRole(ColorRole::Accent), .borderWidth = 1.5F * s, .radius = half}),
              {x - half, y - half, x + half, y + half});
      }
    }
    m_host.window->input().forgetDetached();
  }

  // The bar.

  PageEdit::Bar PageEdit::barNow() const {
    if (m_open) {
      return {.look = m_open->words.look(), .under = m_open->words.under(), .align = m_open->words.align(), .kind = 1};
    }
    return {.kind = m_picture ? 2 : 0};
  }

  void PageEdit::syncBar() {
    m_host.history();
    if (const Bar now = barNow(); now != m_bar) {
      m_bar = now;
      m_host.bars();
    }
  }

  void PageEdit::style(const std::function<void(annot::Look&, bool&)>& change) {
    if (m_open) {
      m_open->words.restyle(change);
      edited();
      focusKeys();
    }
  }

  void PageEdit::addTools(Flex& bar, bool wide) {
    forgetBar();
    const float s = m_host.window->uiScale();
    const float side = Tokens::sizeControlM * s;
    m_bar = barNow();
    const auto tool = [&](Button** out, const char* glyph, const char* tip, bool on, std::function<void()> run) {
      bar.addChild(ui::button({.out = out, .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .selected = on,
                               .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(tip), .radius = side / 2.0F, .width = side, .height = side,
                               .onClick = std::move(run)}));
    };
    const auto choice = [&](Button** out, std::string text, const char* tip, float most, std::function<void()> run) {
      bar.addChild(ui::button({.out = out, .text = std::move(text), .glyph = std::string("chevron-down"), .glyphSize = Tokens::sizeSymbolInline * s,
                               .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(tip), .maxWidth = most, .radius = side / 2.0F, .height = side,
                               .onClick = std::move(run), .configure = [](Button& b) { b.setGlyphTrailing(true); }}));
    };
    if (m_bar.kind == 0) {
      bar.addChild(ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s},
                           ui::label({.text = i18n::tr("viewer.edit.hint"), .fontSize = Style::fontSizeBody * s,
                                      .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1})));
      tool(nullptr, "photo-plus", "viewer.edit.add-picture", false, [this] { addPicture(); });
      return;
    }
    if (m_bar.kind == 2) {
      bar.addChild(ui::button({.text = i18n::tr("viewer.edit.replace"), .variant = ButtonVariant::Ghost, .radius = side / 2.0F, .height = side,
                               .onClick = [this] { swapPicture(); }}));
      tool(nullptr, "trash", "viewer.edit.remove-picture", false, [this] { remove(); });
      return;
    }
    const annot::Look& look = m_bar.look;
    choice(&m_fontButton, fontName(look), "viewer.type.font", (wide ? 168.0F : 104.0F) * s, [this] { fontMenu(); });
    choice(&m_sizeButton, sizeText(look.size), "viewer.type.size", 72.0F * s, [this] { sizeMenu(); });
    tool(nullptr, "bold", "viewer.type.bold", look.bold,
         [this] { style([on = !m_bar.look.bold](annot::Look& l, bool&) { l.bold = on; }); });
    if (wide) {
      tool(nullptr, "italic", "viewer.edit.italic", look.italic,
           [this] { style([on = !m_bar.look.italic](annot::Look& l, bool&) { l.italic = on; }); });
      tool(nullptr, "underline", "viewer.edit.underline", m_bar.under,
           [this] { style([on = !m_bar.under](annot::Look&, bool& under) { under = on; }); });
    }
    auto dot = ui::button({.out = &m_colorButton, .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.type.color"), .radius = side / 2.0F,
                           .width = side, .height = side, .onClick = [this] { colorMenu(); }});
    const float round = 16.0F * s;
    auto fill = ui::box({.fill = fixedColorSpec(rgbHex(look.rgb)), .border = colorSpecFromRole(ColorRole::Label2),
                         .borderWidth = std::max(1.0F, s), .radius = round / 2.0F, .width = round, .height = round});
    fill->setParticipatesInLayout(false);
    fill->setPosition((side - round) / 2.0F, (side - round) / 2.0F);
    dot->addChild(std::move(fill));
    bar.addChild(std::move(dot));
    tool(&m_alignButton, kAligns[static_cast<std::size_t>(m_bar.align)].first, "viewer.edit.align", false, [this] { alignMenu(); });
    tool(nullptr, "trash", "viewer.edit.remove-text", false, [this] { remove(); });
  }

  namespace {
    void menuUnder(AppWindow& window, Button* button, std::vector<ContextMenuControlEntry> entries, std::function<void(std::int32_t)> picked) {
      if (button == nullptr) {
        return;
      }
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(button, 0.0F, 0.0F, x, y);
      window.openContextMenu(std::move(entries), x, y, std::move(picked), AppWindow::ContextMenuOrigin::PopupButton);
    }
  } // namespace

  std::string PageEdit::fontName(const annot::Look& look) const {
    if (m_open) {
      if (const auto it = m_open->fonts.find(look.font); it != m_open->fonts.end()) {
        return it->second;
      }
    }
    return familyOf(look);
  }

  void PageEdit::fontMenu() {
    if (!m_open) {
      return;
    }
    // Those of the file first: a person can go back to them.
    constexpr std::int32_t kOwn = 100000;
    std::vector<ContextMenuControlEntry> entries;
    const auto& own = m_open->looks;
    for (std::size_t i = 0; i < own.size(); ++i) {
      const std::string style = own[i].bold && own[i].italic ? ", " + i18n::tr("viewer.type.bold") + ", " + i18n::tr("viewer.edit.italic")
                              : own[i].bold                  ? ", " + i18n::tr("viewer.type.bold")
                              : own[i].italic                ? ", " + i18n::tr("viewer.edit.italic")
                                                             : std::string{};
      entries.push_back({.id = kOwn + static_cast<std::int32_t>(i), .label = fontName(own[i]) + style, .radio = true,
                         .toggleState = own[i].font == m_bar.look.font ? 1 : 0});
    }
    if (!own.empty()) {
      entries.push_back({.separator = true});
    }
    const std::string now = m_open->fonts.contains(m_bar.look.font) ? std::string{} : familyOf(m_bar.look);
    const auto& all = typeFamilies();
    for (std::size_t i = 0; i < all.size(); ++i) {
      entries.push_back({.id = static_cast<std::int32_t>(i), .label = all[i], .radio = true, .toggleState = all[i] == now ? 1 : 0});
    }
    menuUnder(*m_host.window, m_fontButton, std::move(entries), [this, own, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
      if (const auto i = static_cast<std::size_t>(id - kOwn); !alive.expired() && id >= kOwn && i < own.size()) {
        style([from = own[i]](annot::Look& look, bool&) {
          look.family = from.family;
          look.font = from.font;
          look.bold = from.bold;
          look.italic = from.italic;
        });
        return;
      }
      if (!alive.expired() && id >= 0 && static_cast<std::size_t>(id) < typeFamilies().size()) {
        style([family = typeFamilies()[static_cast<std::size_t>(id)]](annot::Look& look, bool&) {
          look.family = family;
          look.font = 0;
        });
      }
    });
  }

  void PageEdit::sizeMenu() {
    std::vector<ContextMenuControlEntry> entries;
    for (std::size_t i = 0; i < kSizes.size(); ++i) {
      entries.push_back({.id = static_cast<std::int32_t>(i), .label = std::to_string(kSizes[i]), .radio = true,
                         .toggleState = std::abs(m_bar.look.size - static_cast<float>(kSizes[i])) < 0.05F ? 1 : 0});
    }
    menuUnder(*m_host.window, m_sizeButton, std::move(entries), [this, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
      if (!alive.expired() && id >= 0 && static_cast<std::size_t>(id) < kSizes.size()) {
        style([size = static_cast<float>(kSizes[static_cast<std::size_t>(id)])](annot::Look& look, bool&) { look.size = size; });
      }
    });
  }

  void PageEdit::colorMenu() {
    std::vector<ContextMenuControlEntry> entries;
    std::vector<std::uint32_t> colors;
    const auto offer = [&](std::uint32_t rgb, std::string label) {
      entries.push_back({.id = static_cast<std::int32_t>(colors.size()), .label = std::move(label), .radio = true,
                         .toggleState = m_bar.look.rgb == rgb ? 1 : 0, .indicatorColor = fixedColorSpec(rgbHex(rgb))});
      colors.push_back(rgb);
    };
    // The page's own come first, so a word can match the heading beside it.
    if (const auto it = m_open ? m_blocks.find(m_open->page) : m_blocks.end(); it != m_blocks.end()) {
      constexpr std::size_t kMost = 4;
      for (const std::uint32_t rgb : it->second.colors) {
        const auto alike = [rgb](std::uint32_t other) { return apart(rgb, other) < 60; };
        if (colors.size() < kMost && std::ranges::none_of(colors, alike) && std::ranges::none_of(kInks, alike, &Ink::rgb)) {
          offer(rgb, i18n::tr("viewer.edit.of-page", "color", i18n::tr("viewer.edit.colors." + std::string(colorName(rgb)))));
        }
      }
      if (!colors.empty()) {
        entries.push_back({.separator = true});
      }
    }
    for (const Ink& ink : kInks) {
      offer(ink.rgb, i18n::tr("viewer.type." + std::string(ink.name)));
    }
    menuUnder(*m_host.window, m_colorButton, std::move(entries), [this, colors, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
      if (!alive.expired() && id >= 0 && static_cast<std::size_t>(id) < colors.size()) {
        style([rgb = colors[static_cast<std::size_t>(id)]](annot::Look& look, bool&) { look.rgb = rgb; });
      }
    });
  }

  void PageEdit::alignMenu() {
    std::vector<ContextMenuControlEntry> entries;
    for (std::size_t i = 0; i < kAligns.size(); ++i) {
      entries.push_back({.id = static_cast<std::int32_t>(i), .label = i18n::tr("viewer.edit.align-" + std::string(kAligns[i].second)), .radio = true,
                         .toggleState = static_cast<std::size_t>(m_bar.align) == i ? 1 : 0});
    }
    menuUnder(*m_host.window, m_alignButton, std::move(entries), [this, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
      if (!alive.expired() && m_open && id >= 0 && static_cast<std::size_t>(id) < kAligns.size()) {
        m_open->words.setAlign(static_cast<WordAlign>(id));
        edited();
        focusKeys();
      }
    });
  }

} // namespace viewer
