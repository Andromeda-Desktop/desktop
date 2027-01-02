#include "word_edit.h"

#include "app/app_window.h"
#include "app/command_table.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "core/text_clipboard.h"
#include "platform/input_events.h"
#include "render/scene/input_area.h"
#include "render/scene/text_input_client.h"
#include "render/scene/text_input_service.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr std::chrono::milliseconds kCaretRest{650};
    constexpr std::size_t kMostText = 16U << 20; // bytes of one paste

    // As `Key` in andromeda-office/word/src/pen.rs.
    enum : std::uint32_t { Left, Right, Up, Down, Home, End, WordLeft, WordRight, ParagraphUp, ParagraphDown, PageUp, PageDown, Top, Bottom, All };

    std::string utf8(std::uint32_t c) {
      char out[8] = {};
      return xkb_keysym_to_utf8(xkb_utf32_to_keysym(c), out, sizeof(out)) > 1 ? std::string(out) : std::string{};
    }

    template <typename T> T read(std::span<const std::uint8_t> bytes, std::size_t at) {
      T out{};
      if (at + sizeof(T) <= bytes.size()) {
        std::memcpy(&out, bytes.data() + at, sizeof(T));
      }
      return out;
    }
  } // namespace

  // The keys, those of input methods included.
  class WordEdit::Keys final : public TextInputClient {
  public:
    explicit Keys(WordEdit& edit) : m_edit(edit) {}
    ~Keys() override {
      if (m_service != nullptr) {
        m_service->clearFocusedClient(this);
      }
    }
    Keys(const Keys&) = delete;
    Keys& operator=(const Keys&) = delete;

    [[nodiscard]] TextInputState textInputState() const override {
      TextInputState out;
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
      m_edit.m_preedit = edit.hasPreedit ? edit.preeditText : std::string{};
      if (edit.hasCommitText && !edit.commitText.empty()) {
        m_edit.type(edit.commitText);
      }
      m_edit.paintAll();
    }

    void textInputResetPreedit() override {
      if (!std::exchange(m_edit.m_preedit, {}).empty()) {
        m_edit.paintAll();
      }
    }

    void textInputActivated(TextInputService& service) override { m_service = &service; }
    void textInputDeactivated(TextInputService& service) override {
      if (m_service == &service) {
        m_service = nullptr;
      }
    }

    void tell() {
      if (m_service != nullptr) {
        m_service->notifyClientStateChanged(this, TextInputChangeCause::Other);
      }
    }

    InputArea* area = nullptr; // takes the focus; lies on the page with the caret
    std::size_t page = 0;

  private:
    WordEdit& m_edit;
    TextInputService* m_service = nullptr;
  };

  WordEdit::WordEdit(Host host) : m_host(std::move(host)), m_keys(std::make_unique<Keys>(*this)) {}

  WordEdit::~WordEdit() = default;

  // What goes to the helper, one after the other. A change says where it is made when the caret was put there since the
  // change before, so that the changes alone make the document again after a crash.

  void WordEdit::act(Act act) {
    m_acts.push_back(std::move(act));
    next();
  }

  void WordEdit::move(std::uint32_t key, bool extend) {
    m_next.clear();
    act({.msg = {.op = preview::op::Pen, .a = preview::kPenKey, .b = key, .c = extend ? 1U : 0U}, .payload = {}, .looks = {}, .text = {}});
  }

  void WordEdit::change(std::uint32_t what, std::uint32_t which, std::string looks, std::string text) {
    act({.msg = {.op = preview::op::PenChange, .a = what, .b = which}, .payload = {}, .looks = std::move(looks), .text = std::move(text)});
  }

  void WordEdit::type(std::string text) {
    std::string looks;
    for (const std::string& look : std::exchange(m_next, {})) {
      looks += look + '\t';
    }
    change(preview::kPenWrite, 0, std::move(looks), std::move(text));
  }

  void WordEdit::next() {
    while (!m_moving && !m_acts.empty() && m_host.helper() != nullptr) {
      Act act = std::move(m_acts.front());
      m_acts.pop_front();
      if (act.msg.op == preview::op::Pen) {
        ask(act);
        continue;
      }
      if (!m_writable) {
        continue;
      }
      std::string body = (std::exchange(m_moved, false) ? m_place : std::string{}) + '\n' + act.looks + '\n' + act.text;
      act.msg.c = m_host.saved() ? 1 : 0;
      m_host.change(act.msg, {body.begin(), body.end()}, [this] { changed(); });
    }
  }

  void WordEdit::ask(const Act& act) {
    const bool moves = act.msg.a != preview::kPenWhere;
    m_moving = moves;
    m_moved = m_moved || moves;
    m_host.helper()->request(act.msg, act.payload, [this, moves, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
      if (alive.expired()) {
        return;
      }
      if (moves) {
        m_moving = false;
      }
      take(reply, !m_selecting);
      next();
    });
  }

  void WordEdit::changed() {
    if (m_host.helper() != nullptr) {
      ask({.msg = {.op = preview::op::Pen, .a = preview::kPenWhere}, .payload = {}, .looks = {}, .text = {}});
    }
  }

  void WordEdit::goOn() {
    m_focused = true;
    m_moved = false;
    changed();
  }

  void WordEdit::begin() {
    m_focused = true;
    m_host.helper()->request({.op = preview::op::Pen, .a = preview::kPenWhere}, [this, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
      if (!alive.expired()) {
        take(reply, false); // a file opens where it was left
      }
    });
  }

  void WordEdit::take(const preview::HelperReply& reply, bool follow) {
    constexpr std::size_t kHead = 36;
    constexpr std::size_t kBox = 20;
    if (reply.msg.op != preview::op::PenReply || reply.data == nullptr) {
      return;
    }
    const auto bytes = reply.data->bytes();
    const std::size_t count = reply.msg.b;
    const std::size_t place = reply.msg.a;
    const auto font = read<std::uint32_t>(bytes, 28);
    const auto style = read<std::uint32_t>(bytes, 32);
    if (bytes.size() < kHead + count * kBox + place + font + style) {
      return;
    }
    m_writable = (reply.msg.c & 1) != 0;
    const auto page = read<std::uint32_t>(bytes, 0);
    m_page = page == UINT32_MAX ? std::nullopt : std::optional<std::size_t>(page);
    if (m_page) {
      const auto x = read<float>(bytes, 4);
      const auto top = read<float>(bytes, 8);
      m_at = m_host.fromFile(page, {x, top, x, top + read<float>(bytes, 12)});
    }
    const auto bits = read<std::uint32_t>(bytes, 16);
    Looks looks{.bold = (bits & 1) != 0, .italic = (bits & 2) != 0, .under = (bits & 4) != 0, .struck = (bits & 8) != 0,
                .raised = static_cast<int>(bits >> 4 & 3), .align = static_cast<int>(bits >> 6 & 3), .size = read<float>(bytes, 20),
                .color = (bits & 256) != 0 ? std::optional(read<std::uint32_t>(bytes, 24)) : std::nullopt, .font = {}, .style = {}};
    m_boxes.clear();
    for (std::size_t i = 0; i < count; ++i) {
      const std::size_t at = kHead + i * kBox;
      const auto on = read<std::uint32_t>(bytes, at);
      m_boxes.emplace_back(on, m_host.fromFile(on, read<RectF>(bytes, at + 4)));
    }
    const auto* text = reinterpret_cast<const char*>(bytes.data()) + kHead + count * kBox;
    m_place.assign(text, place);
    looks.font.assign(text + place, font);
    looks.style.assign(text + place + font, style);
    if (m_next.empty() && looks != m_looks) {
      m_looks = std::move(looks);
      m_host.looks();
    }
    m_due = true;
    m_dueShow = follow;
    arrived();
  }

  void WordEdit::arrived() {
    if (!m_due || (m_page && m_host.coming(*m_page)) || std::ranges::any_of(m_boxes, [this](const auto& box) { return m_host.coming(box.first); })) {
      return;
    }
    m_due = false;
    paintAll();
    blink(m_focused);
    m_keys->tell();
    if (m_dueShow && m_page && m_focused) {
      m_host.reveal(*m_page, m_at);
    }
  }

  // The pointer.

  bool WordEdit::covers(std::size_t page, annot::Point at) const {
    return std::ranges::any_of(m_boxes, [&](const auto& box) {
      const RectF& r = box.second;
      return box.first == page && at.x >= r.x0 && at.x <= r.x1 && at.y >= r.y0 && at.y <= r.y1;
    });
  }

  void WordEdit::press(std::size_t page, annot::Point at, bool pressed, std::uint32_t time, bool shift, bool ctrl) {
    if (!pressed) {
      m_selecting = false;
      return;
    }
    if (ctrl && m_host.follow(page, at)) {
      return;
    }
    const float zoom = m_host.zoom();
    const int count = m_clicks.press(time, at.x * zoom, at.y * zoom);
    const std::uint32_t how = shift ? 1 : count == 1 ? 0 : static_cast<std::uint32_t>(count);
    m_selecting = count == 1;
    m_focused = true;
    m_next.clear();
    const annot::Point there = m_host.toFile(page, at);
    std::vector<std::uint8_t> payload(8);
    std::memcpy(payload.data(), &there.x, 4);
    std::memcpy(payload.data() + 4, &there.y, 4);
    act({.msg = {.op = preview::op::Pen, .a = preview::kPenPress, .b = how, .c = static_cast<std::uint32_t>(page)},
         .payload = std::move(payload), .looks = {}, .text = {}});
  }

  void WordEdit::motion(std::size_t page, annot::Point at) {
    if (!m_selecting) {
      return;
    }
    const annot::Point there = m_host.toFile(page, at);
    std::vector<std::uint8_t> payload(8);
    std::memcpy(payload.data(), &there.x, 4);
    std::memcpy(payload.data() + 4, &there.y, 4);
    Act step{.msg = {.op = preview::op::Pen, .a = preview::kPenPress, .b = 1, .c = static_cast<std::uint32_t>(page)},
             .payload = std::move(payload), .looks = {}, .text = {}};
    // Only the last of those that wait counts.
    if (!m_acts.empty() && m_acts.back().msg.op == step.msg.op && m_acts.back().msg.a == step.msg.a && m_acts.back().msg.b == 1) {
      m_acts.back() = std::move(step);
      return;
    }
    act(std::move(step));
  }

  // The keys.

  void WordEdit::selectAll() {
    m_focused = true;
    move(All, false);
  }

  void WordEdit::copy(bool cut) {
    if (!selected() || m_host.helper() == nullptr) {
      return;
    }
    m_host.helper()->request({.op = preview::op::Pen, .a = preview::kPenText}, [this, cut, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
      TextClipboard* clipboard = Input::textClipboard();
      if (alive.expired() || clipboard == nullptr || reply.msg.op != preview::op::SelectReply || reply.data == nullptr) {
        return;
      }
      const auto bytes = reply.data->bytes();
      clipboard->setClipboardText(std::string(reinterpret_cast<const char*>(bytes.data()), std::min<std::size_t>(reply.msg.a, bytes.size())));
      if (cut) {
        erase();
      }
    });
  }

  void WordEdit::pageBreak() { type("\f"); }

  void WordEdit::erase() {
    if (selected()) {
      change(preview::kPenRub);
    }
  }

  void WordEdit::paste() {
    if (TextClipboard* clipboard = Input::textClipboard()) {
      clipboard->requestClipboardText([this, alive = std::weak_ptr<bool>(m_alive)](const std::optional<std::string>& text) {
        if (!alive.expired() && text && !text->empty() && text->size() <= kMostText) {
          type(*text);
        }
      });
    }
  }

  void WordEdit::look(const std::string& what) {
    constexpr std::string_view kOfParagraphs = "alny";
    if (selected() || what.empty() || kOfParagraphs.contains(what.front())) {
      change(preview::kPenLook, 0, what);
      return;
    }
    std::erase_if(m_next, [&](const std::string& other) { return other.front() == what.front(); });
    m_next.push_back(what);
    const bool on = what.ends_with('1');
    switch (what.front()) {
    case 'b': m_looks.bold = on; break;
    case 'i': m_looks.italic = on; break;
    case 'u': m_looks.under = on; break;
    case 's': m_looks.struck = on; break;
    case 'f': m_looks.font = what.substr(1); break;
    default: break;
    }
    m_host.looks();
  }

  void WordEdit::key(std::uint32_t sym, std::uint32_t utf32, std::uint32_t modifiers, bool preedit) {
    const bool ctrl = (modifiers & KeyMod::Ctrl) != 0;
    const bool shift = (modifiers & KeyMod::Shift) != 0;
    const bool alt = (modifiers & KeyMod::Alt) != 0;
    if (preedit) {
      m_preedit = utf32 != 0 ? utf8(utf32) : std::string{};
      paintAll();
      return;
    }
    if (!std::exchange(m_preedit, {}).empty()) {
      paintAll();
    }
    if (sym >= XKB_KEY_F1 && sym <= XKB_KEY_F35) { // they write nothing, and a command of the window can have them
      (void)m_host.window->commands().handleKey(sym, modifiers);
      return;
    }
    const auto turn = [&](char what, bool on) { look(std::format("{}{}", what, on ? 0 : 1)); };
    if (ctrl && !alt) {
      switch (xkb_keysym_to_lower(sym)) {
      case XKB_KEY_a: selectAll(); return;
      case XKB_KEY_c:
      case XKB_KEY_Insert: copy(); return;
      case XKB_KEY_x: copy(true); return;
      case XKB_KEY_v: paste(); return;
      case XKB_KEY_z: m_host.history(shift); return;
      case XKB_KEY_y: m_host.history(true); return;
      case XKB_KEY_b: turn('b', m_looks.bold); return;
      case XKB_KEY_i: turn('i', m_looks.italic); return;
      case XKB_KEY_u: turn('u', m_looks.under); return;
      case XKB_KEY_l: look("a0"); return;
      case XKB_KEY_e: look("a1"); return;
      case XKB_KEY_r: look("a2"); return;
      case XKB_KEY_j: look("a3"); return;
      case XKB_KEY_m: look(shift ? "n-1" : "n1"); return;
      case XKB_KEY_space: look("x"); return;
      case XKB_KEY_equal:
      case XKB_KEY_plus: look(shift || sym == XKB_KEY_plus ? (m_looks.raised == 1 ? "r0" : "r1") : (m_looks.raised == 2 ? "r0" : "r2")); return;
      case XKB_KEY_bracketleft:
      case XKB_KEY_bracketright:
        if (m_looks.size > 0.0F) {
          look(std::format("z{}", std::max(1.0F, m_looks.size + (sym == XKB_KEY_bracketleft ? -1.0F : 1.0F))));
        }
        return;
      default: break;
      }
    }
    switch (sym) {
    case XKB_KEY_Left:
    case XKB_KEY_KP_Left: move(ctrl ? WordLeft : Left, shift); return;
    case XKB_KEY_Right:
    case XKB_KEY_KP_Right: move(ctrl ? WordRight : Right, shift); return;
    case XKB_KEY_Up:
    case XKB_KEY_KP_Up: move(ctrl ? ParagraphUp : Up, shift); return;
    case XKB_KEY_Down:
    case XKB_KEY_KP_Down: move(ctrl ? ParagraphDown : Down, shift); return;
    case XKB_KEY_Home:
    case XKB_KEY_KP_Home: move(ctrl ? Top : Home, shift); return;
    case XKB_KEY_End:
    case XKB_KEY_KP_End: move(ctrl ? Bottom : End, shift); return;
    case XKB_KEY_Page_Up:
    case XKB_KEY_KP_Page_Up: move(PageUp, shift); return;
    case XKB_KEY_Page_Down:
    case XKB_KEY_KP_Page_Down: move(PageDown, shift); return;
    case XKB_KEY_BackSpace: change(preview::kPenRub, ctrl ? 2 : 0); return;
    case XKB_KEY_Delete:
    case XKB_KEY_KP_Delete: change(preview::kPenRub, ctrl ? 3 : 1); return;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
      if (shift || ctrl) {
        // A line in the same paragraph, or the next page.
        type(shift ? "\u2028" : "\f");
      } else {
        change(preview::kPenEnter);
      }
      return;
    case XKB_KEY_Tab: type("\t"); return;
    case XKB_KEY_Escape:
      if (selected()) {
        move(Right, false);
      }
      return;
    default: break;
    }
    if (utf32 >= 0x20 && utf32 != 0x7F && !ctrl && !alt) {
      type(utf8(utf32));
    }
  }

  bool WordEdit::onKey(const KeyboardEvent& event) {
    if (!m_focused || m_keys->area != nullptr || !event.pressed) {
      return false;
    }
    key(event.sym, event.utf32, event.modifiers, event.preedit);
    return true;
  }

  // The caret and what is selected, over the pages.

  void WordEdit::focus() {
    if (m_focused && m_keys->area != nullptr) {
      m_host.window->input().setFocus(m_keys->area);
      blink(true);
    }
  }

  void WordEdit::blink(bool rest) {
    m_caretShown = true;
    if (m_caret != nullptr) {
      m_caret->setOpacity(m_focused && m_boxes.empty() ? 1.0F : 0.0F);
    }
    if (!rest) {
      m_blink.stop();
      return;
    }
    m_blink.start(kCaretRest, [this] {
      m_blink.startRepeating(std::chrono::milliseconds(static_cast<int>(Tokens::motionCaretBlinkMs)), [this] {
        m_caretShown = !m_caretShown;
        if (m_caret != nullptr) {
          m_caret->setOpacity(m_caretShown && m_boxes.empty() ? 1.0F : 0.0F);
          m_host.window->invalidate();
        }
      });
    });
  }

  void WordEdit::build(std::size_t page, Node& sheet) {
    if (m_layers.size() <= page) {
      m_layers.resize(page + 1, nullptr);
    }
    auto layer = ui::node({.participatesInLayout = false});
    layer->setFrameSize(sheet.width(), sheet.height());
    m_layers[page] = sheet.addChild(std::move(layer));
    paint(page);
  }

  void WordEdit::forget() {
    m_layers.clear();
    m_caret = nullptr;
    m_keys->area = nullptr;
    m_selecting = false;
  }

  void WordEdit::paintAll() {
    for (std::size_t page = 0; page < m_layers.size(); ++page) {
      const bool has = m_page == page || std::ranges::any_of(m_boxes, [&](const auto& b) { return b.first == page; });
      if (m_layers[page] != nullptr && (has || !m_layers[page]->children().empty())) {
        paint(page);
      }
    }
    m_host.window->invalidate();
  }

  void WordEdit::paint(std::size_t page) {
    if (page >= m_layers.size() || m_layers[page] == nullptr) {
      return;
    }
    Node* layer = m_layers[page];
    const bool here = m_page == page;
    // The area with the focus stays; the rest is made anew.
    std::vector<std::unique_ptr<Node>> old;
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
    for (const auto& [on, box] : m_boxes) {
      if (on == page) {
        place(ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .opacity = 0.28F}), {box.x0 * zoom, box.y0 * zoom, box.x1 * zoom, box.y1 * zoom});
      }
    }
    if (here) {
      const float wide = std::max(1.0F, std::round(1.5F * s));
      const float x = std::round(m_at.x0 * zoom);
      const float y = std::round(m_at.y0 * zoom);
      const float tall = std::max(wide, std::round(m_at.y1 * zoom) - y);
      float along = x;
      if (!m_preedit.empty()) {
        // What an input method has so far, until it is done.
        auto label = ui::label({.text = m_preedit, .fontSize = tall * 0.75F, .color = fixedColorSpec(rgbHex(0x000000)), .maxLines = 1});
        Node* shown = place(std::move(label), {x, y, x + tall * 0.6F * static_cast<float>(m_preedit.size()), y + tall});
        along = x + shown->width();
      }
      m_caret = static_cast<Box*>(place(ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .opacity = m_focused && m_caretShown && m_boxes.empty() ? 1.0F : 0.0F}),
                                        {along, y, along + wide, y + tall}));
      if (m_keys->area == nullptr || m_keys->page != page) {
        if (m_keys->area != nullptr && m_keys->page < m_layers.size() && m_layers[m_keys->page] != nullptr) {
          old.push_back(m_layers[m_keys->page]->removeChild(m_keys->area));
        }
        auto area = ui::inputArea({.focusable = true, .textInputClient = m_keys.get(), .hitTestVisible = false});
        area->setOnKeyDown([this](const InputArea::KeyData& k) { key(k.sym, k.utf32, k.modifiers, k.preedit); });
        area->setCapturesTab(true);
        m_keys->area = area.get();
        m_keys->page = page;
        place(std::move(area), {0.0F, 0.0F, 1.0F, 1.0F});
        DeferredCall::callLaterIfAlive(m_alive, [this] { focus(); });
      } else if (m_focused && !m_keys->area->focused()) {
        DeferredCall::callLaterIfAlive(m_alive, [this] { focus(); });
      }
    }
    m_host.window->input().forgetDetached();
  }

} // namespace viewer
