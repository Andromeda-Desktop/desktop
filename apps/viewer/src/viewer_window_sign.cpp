#include "viewer_window.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "picture_node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/segmented.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "wayland/wayland_seat.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

// The word Sign: forms, words typed anywhere on a page, ticks and signatures.
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr float kTypedSize = 12.0F; // points
    constexpr float kTypedPad = 2.0F;   // points the helper keeps free around typed words
    constexpr float kTickSize = 15.0F;
    constexpr const char* kTick = "✓";
    constexpr float kSignWidth = 150.0F; // points: a signature fits in this box
    constexpr float kSignHeight = 52.0F;

    // The field keeps room of its own round its words; this puts them where the page will show them.
    void placeInput(Input& input, bool lines, float w, float h, float zoom) {
      constexpr float kBeside = 3.0F;
      const float above = lines ? Style::spaceSm - kTypedPad * zoom : 0.0F;
      input.setPosition(-kBeside, -above);
      input.setControlHeight(h + 2.0F * above);
      input.setSize(w + 2.0F * kBeside, h + 2.0F * above);
    }
    constexpr const char* kSignFamily = "Z003, URW Chancery L, Dancing Script, cursive, serif";

    // Fontconfig has metric twins for these: the same letters the helper draws with.
    const char* familyOf(Field::Face face) {
      return face == Field::Face::Serif ? "Times" : face == Field::Face::Mono ? "Courier" : "Helvetica";
    }

    // The largest size that fits a line of this height, as the helper picks it.
    float sizeFor(const Field& field) {
      if (field.size > 0.0F) {
        return field.size;
      }
      return field.has(Field::kLines) ? 12.0F : std::max(4.0F, (field.box.y1 - field.box.y0) / 1.35F);
    }

    RectF fitted(const annot::Signature& image, const RectF& room) {
      const float w = static_cast<float>(image.width);
      const float h = static_cast<float>(image.height);
      const float scale = std::min((room.x1 - room.x0) / w, (room.y1 - room.y0) / h);
      const float x = (room.x0 + room.x1 - w * scale) / 2.0F;
      const float y = (room.y0 + room.y1 - h * scale) / 2.0F;
      return {x, y, x + w * scale, y + h * scale};
    }

    RectF inside(const RectF& box) {
      const float pad = std::min(3.0F, (box.y1 - box.y0) * 0.08F);
      return {box.x0 + pad, box.y0 + pad, box.x1 - pad, box.y1 - pad};
    }
  } // namespace

  // Boxes of the form.

  void ViewerWindow::requestFields() {
    if (std::exchange(m_fieldsAsked, true)) {
      m_fieldsStale = true;
      return;
    }
    m_helper->request({.op = preview::op::Fields}, [this, generation = m_generation](const preview::HelperReply& reply) {
      if (generation != m_generation) {
        return;
      }
      m_fieldsAsked = false;
      if (std::exchange(m_fieldsStale, false)) {
        requestFields();
        return;
      }
      std::vector<Field> fields = reply.msg.op == preview::op::FieldsReply && reply.data != nullptr
          ? readFields(reply.data->bytes(), reply.msg.b)
          : std::vector<Field>{};
      std::erase_if(fields, [this](const Field& f) { return f.page >= m_model.pageCount(); });
      for (Field& f : fields) {
        f.box = fromFile(f.page, f.box);
        if (f.kind == Field::Kind::Signature) {
          requestMarks(f.page); // is it signed?
        }
      }
      if (m_fields.empty() && !fields.empty()) {
        kLog.info("a form with {} boxes", fields.size());
      }
      m_fields = std::move(fields);
      refreshMarks();
      refreshFilled();
    });
  }

  void ViewerWindow::refreshFilled() {
    const Filled filled = countFilled(m_fields, [this](const Field& f) { return signedAt(f); });
    if (filled != m_filled) {
      m_filled = filled;
      kLog.info("form: {} of {} filled in", filled.done, filled.all);
      refreshBars();
    }
  }

  const Field* ViewerWindow::fieldById(std::uint32_t id) const {
    const auto it = std::ranges::find(m_fields, id, &Field::id);
    return it != m_fields.end() ? &*it : nullptr;
  }

  bool ViewerWindow::signedAt(const Field& field) const {
    if (field.page >= m_marks.size()) {
      return false;
    }
    return std::ranges::any_of(m_marks[field.page].marks, [&](const Mark& mark) {
      const float x = (mark.area.x0 + mark.area.x1) / 2.0F;
      const float y = (mark.area.y0 + mark.area.y1) / 2.0F;
      return (mark.kind == preview::kAnnotStamp || mark.kind == preview::kAnnotInk) && x >= field.box.x0 && x <= field.box.x1
          && y >= field.box.y0 && y <= field.box.y1;
    });
  }

  void ViewerWindow::addFieldMarks(Node& layer, std::size_t page) {
    if (m_tool != Tool::Select && wordOf(m_tool) != Word::Sign) {
      return;
    }
    const float s = m_window.uiScale();
    const float zoom = m_model.zoom();
    for (const Field& f : m_fields) {
      if (f.page != page || !f.open()) {
        continue;
      }
      const float w = (f.box.x1 - f.box.x0) * zoom;
      const float h = (f.box.y1 - f.box.y0) * zoom;
      const auto add = [&](std::unique_ptr<Box> box, float grow) {
        box->setParticipatesInLayout(false);
        box->setPosition(f.box.x0 * zoom - grow, f.box.y0 * zoom - grow);
        layer.addChild(std::move(box));
      };
      const float radius = std::min(3.0F * s, h / 2.0F);
      add(ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .radius = radius, .width = w, .height = h, .opacity = 0.10F}), 0.0F);
      if (f.id == m_fieldFocus) {
        const float ring = 2.0F * s;
        add(ui::box({.border = colorSpecFromRole(ColorRole::Accent), .borderWidth = ring, .radius = radius + ring, .width = w + 2.0F * ring,
                     .height = h + 2.0F * ring}), ring);
      }
    }
  }

  void ViewerWindow::setField(const Field& field, const std::string& value) {
    std::uint64_t kept = 0;
    if (field.kind == Field::Kind::Text) {
      // The page shows the new words at once, not when the helper has drawn them.
      kept = keepInk({.page = field.page, .words = [this, field, value](Node& layer, float zoom) {
        const float w = (field.box.x1 - field.box.x0) * zoom;
        const float h = (field.box.y1 - field.box.y0) * zoom;
        auto cover = ui::box({.fill = paperSpec(m_paper), .width = w, .height = h});
        cover->setParticipatesInLayout(false);
        cover->setPosition(field.box.x0 * zoom, field.box.y0 * zoom);
        layer.addChild(std::move(cover));
        if (value.empty() || field.has(Field::kPassword | Field::kCells | Field::kLines)) {
          return;
        }
        auto words = ui::label({.text = value, .fontSize = sizeFor(field) * zoom, .fontFamily = familyOf(field.face),
                                .color = m_paper == Paper::White ? fixedColorSpec(rgbHex(field.rgb)) : inkSpec(m_paper),
                                .width = w - 2.0F * kTypedPad * zoom, .height = h, .maxLines = 1,
                                .textAlign = static_cast<TextAlign>(field.align)});
        words->setParticipatesInLayout(false);
        words->setPosition((field.box.x0 + kTypedPad) * zoom, field.box.y0 * zoom);
        layer.addChild(std::move(words));
      }});
    }
    const std::uint32_t id = field.id;
    change({.msg = {.op = preview::op::FieldSet, .b = id}, .body = {value.begin(), value.end()}},
           [this, kept](std::uint32_t) { inkTaken(kept); },
           [this, kept, id, value](std::uint32_t error) {
             inkDropped(kept);
             if (m_toast) {
               m_toast(i18n::tr(error == preview::kValue ? "viewer.sign.wrong-value" : "viewer.sign.not-filled"), {}, {});
             }
             // Back into the box with what was typed, to put it right.
             if (const Field* again = fieldById(id); error == preview::kValue && again != nullptr && !m_typing
                 && again->kind == Field::Kind::Text) {
               beginTyping(*again);
               m_typing->text = value;
               if (m_typing->input != nullptr) {
                 m_typing->input->setValue(value);
                 m_typing->input->setInvalid(true);
               }
             }
           });
    if (kept != 0) {
      fillMarks(field.page);
    }
  }

  void ViewerWindow::pressField(const Field& field) {
    if (std::exchange(m_fieldFocus, field.kind == Field::Kind::Text ? 0 : field.id) != m_fieldFocus) {
      refreshMarks();
    }
    switch (field.kind) {
    case Field::Kind::Text: beginTyping(field); break;
    case Field::Kind::Check:
    case Field::Kind::Radio: setField(field, field.value.empty() ? "x" : ""); break;
    case Field::Kind::Choice:
    case Field::Kind::List: openChoices(field); break;
    case Field::Kind::Signature: openSignatures(field.id); break;
    case Field::Kind::Button: break;
    }
  }

  void ViewerWindow::openChoices(const Field& field) {
    if (field.page >= m_markLayers.size() || m_markLayers[field.page] == nullptr) {
      return;
    }
    constexpr std::int32_t kOther = -2;
    constexpr std::int32_t kNone = -3;
    std::vector<std::string> now;
    for (std::size_t from = 0; from < field.value.size();) {
      const std::size_t end = std::min(field.value.find('\n', from), field.value.size());
      now.push_back(field.value.substr(from, end - from));
      from = end + 1;
    }
    const bool many = field.has(Field::kMany);
    std::vector<ContextMenuControlEntry> entries;
    for (std::size_t i = 0; i < field.options.size(); ++i) {
      if (!field.options[i].empty()) {
        entries.push_back({.id = static_cast<std::int32_t>(i), .label = field.options[i], .checkmark = many, .radio = !many,
                           .toggleState = std::ranges::contains(now, field.options[i]) ? 1 : 0});
      }
    }
    if (field.has(Field::kTyped) || (!field.value.empty() && !many)) {
      entries.push_back({.separator = true});
    }
    if (field.has(Field::kTyped)) {
      entries.push_back({.id = kOther, .label = i18n::tr("viewer.sign.other")});
    }
    if (!field.value.empty() && !many) {
      entries.push_back({.id = kNone, .label = i18n::tr("viewer.sign.none")});
    }
    float x = 0.0F;
    float y = 0.0F;
    const float zoom = m_model.zoom();
    Node::mapToScene(m_markLayers[field.page], field.box.x0 * zoom, field.box.y1 * zoom, x, y);
    m_window.openContextMenu(std::move(entries), x, y,
                             [this, alive = std::weak_ptr<bool>(m_alive), id = field.id, now, many, generation = m_generation](std::int32_t pick) {
      const Field* f = alive.expired() || generation != m_generation ? nullptr : fieldById(id);
      if (f == nullptr) {
        return;
      }
      if (pick == kOther) {
        beginTyping(*f);
      } else if (pick == kNone) {
        setField(*f, "");
      } else if (pick >= 0 && static_cast<std::size_t>(pick) < f->options.size()) {
        const std::string& option = f->options[static_cast<std::size_t>(pick)];
        if (!many) {
          setField(*f, option);
          return;
        }
        std::string value;
        for (const std::string& other : f->options) {
          if (std::ranges::contains(now, other) != (other == option)) {
            value += (value.empty() ? "" : "\n") + other;
          }
        }
        setField(*f, value);
      }
    }, AppWindow::ContextMenuOrigin::PopupButton);
  }

  void ViewerWindow::focusField(const Field& field) {
    reveal(field.page, field.box);
    if (field.kind == Field::Kind::Text) {
      pressField(field);
      return;
    }
    m_window.input().setFocus(nullptr);
    m_fieldFocus = field.id;
    refreshMarks();
  }

  void ViewerWindow::moveField(std::uint32_t from, bool forward) {
    finishTyping();
    if (const Field* next = nextField(m_fields, from, forward)) {
      focusField(*next);
      return;
    }
    if (std::exchange(m_fieldFocus, 0) != 0) {
      refreshMarks();
    }
    // Past the last box is what comes next: saving it.
    m_window.input().setKeyboardFocus(forward && m_saveButton != nullptr ? m_saveButton->inputArea() : nullptr);
  }

  void ViewerWindow::showNextEmpty() {
    const std::uint32_t from = m_typing ? m_typing->field : m_fieldFocus;
    finishTyping();
    if (const Field* next = nextEmpty(m_fields, from, [this](const Field& f) { return signedAt(f); })) {
      focusField(*next);
    }
  }

  void ViewerWindow::reveal(std::size_t page, const RectF& box) {
    if (m_scroll == nullptr) {
      return;
    }
    const float zoom = m_model.zoom();
    const float margin = Tokens::spaceP40 * m_window.uiScale();
    const float top = m_model.pageBox(page).y0 + box.y0 * zoom;
    const float bottom = m_model.pageBox(page).y0 + box.y1 * zoom;
    const float view = m_scroll->height() - barSpace();
    if (const float at = m_scroll->scrollTarget(); top - margin < at || bottom + margin > at + view) {
      m_scroll->glideTo(std::max(0.0F, (top + bottom - view) / 2.0F));
    }
  }

  void ViewerWindow::clearForm() {
    if (m_fields.empty()) {
      return;
    }
    cancelTyping();
    change({.msg = {.op = preview::op::FormClear}});
  }

  bool ViewerWindow::fieldKey(const KeyboardEvent& event) {
    if (m_mode != Mode::Pdf || (event.modifiers & (KeyMod::Ctrl | KeyMod::Alt)) != 0) {
      return false;
    }
    if (m_stamp && (event.sym == XKB_KEY_Delete || event.sym == XKB_KEY_BackSpace)) {
      removeMark(m_stamp->id);
      return true;
    }
    const Field* field = fieldById(m_fieldFocus);
    const bool tab = event.sym == XKB_KEY_Tab || event.sym == XKB_KEY_ISO_Left_Tab;
    if (field == nullptr) {
      // Tab goes into the form.
      if (tab && wordOf(m_tool) == Word::Sign && m_window.input().focusedArea() == nullptr) {
        const auto first = std::ranges::find_if(m_fields, &Field::open);
        if (first != m_fields.end()) {
          focusField(*first);
          return true;
        }
      }
      return false;
    }
    switch (event.sym) {
    case XKB_KEY_Tab:
    case XKB_KEY_ISO_Left_Tab:
      moveField(m_fieldFocus, event.sym == XKB_KEY_Tab && (event.modifiers & KeyMod::Shift) == 0);
      return true;
    case XKB_KEY_space:
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
    case XKB_KEY_Down:
      if (event.sym == XKB_KEY_Down && field->button()) {
        return false;
      }
      pressField(*field);
      return true;
    case XKB_KEY_Escape:
      m_fieldFocus = 0;
      refreshMarks();
      return true;
    default: return false;
    }
  }

  // Presses and typing on the page.

  void ViewerWindow::signPress(std::size_t page, float x, float y, bool pressed, std::uint32_t /*time*/) {
    if (!pressed) {
      return;
    }
    if (m_fieldFocus != 0) {
      m_fieldFocus = 0;
      refreshMarks();
    }
    const Mark* mark = markAt(page, x, y);
    if (mark != nullptr && (mark->kind == preview::kAnnotStamp || mark->kind == preview::kAnnotText)) {
      const float w = mark->area.x1 - mark->area.x0;
      const float h = mark->area.y1 - mark->area.y0;
      if (m_tool == Tool::Tick && mark->kind == preview::kAnnotText && w < 1.6F * h && h < 2.0F * kTickSize) {
        removeMark(mark->id); // a second press takes a tick back
        return;
      }
      m_stamp = StampFocus{.id = mark->id, .kind = mark->kind, .page = page, .at = mark->area, .box = mark->area,
                           .drag = StampFocus::Drag::Move, .fresh = true, .grab = {x, y}};
      fillMarks(page);
      m_window.invalidate();
      return;
    }
    if (const Field* field = fieldAt(m_fields, page, x, y)) {
      if (m_tool == Tool::Sign && m_signature && field->kind == Field::Kind::Signature) {
        placeSignature(*field);
      } else {
        pressField(*field);
      }
      return;
    }
    switch (m_tool) {
    case Tool::Type: beginTyping(page, annot::Point{x, y}); break;
    case Tool::Tick: tick(page, x, y); break;
    case Tool::Sign: placeSignature(page, x, y); break;
    default: break;
    }
  }

  void ViewerWindow::tick(std::size_t page, float x, float y) {
    const RectF at = toFile(page, {x - kTickSize * 0.45F - kTypedPad, y - kTickSize * 0.62F - kTypedPad, x + kTickSize, y + kTickSize});
    addMark(page, preview::kAnnotText, 0x000000, annot::textBody({at.x0, at.y0}, kTickSize, kTick));
  }

  void ViewerWindow::beginTyping(const Field& field) {
    finishTyping();
    m_fieldFocus = 0;
    m_typing = Typing{.page = field.page, .box = field.box, .field = field.id, .size = sizeFor(field), .text = field.value, .was = field.value};
    showTyping();
  }

  void ViewerWindow::beginTyping(std::size_t page, const annot::Point& at) {
    finishTyping();
    // The press is where the middle of the first line comes.
    const float top = at.y - kTypedSize * 0.6F - kTypedPad;
    m_typing = Typing{.page = page, .box = {at.x - kTypedPad, top, at.x + 4.0F * kTypedSize, top + kTypedSize * 1.2F + 2.0F * kTypedPad}};
    showTyping();
  }

  void ViewerWindow::beginTyping(std::size_t page, const Mark& mark) {
    m_helper->request({.op = preview::op::AnnotText, .b = mark.id},
                      [this, page, mark, generation = m_generation](const preview::HelperReply& reply) {
                        if (generation != m_generation || reply.msg.op != preview::op::AnnotTextReply || reply.data == nullptr
                            || reply.msg.a > reply.data->bytes().size()) {
                          return;
                        }
                        finishTyping();
                        const auto bytes = reply.data->bytes().first(reply.msg.a);
                        const std::string text(bytes.begin(), bytes.end());
                        const float size = reply.msg.c > 0 ? static_cast<float>(reply.msg.c) / 100.0F : kTypedSize;
                        m_typing = Typing{.page = page, .box = mark.area, .mark = mark.id, .size = size, .text = text, .was = text};
                        m_stamp.reset();
                        fillMarks(page);
                        showTyping();
                      });
  }

  std::unique_ptr<Node> ViewerWindow::buildTyping() {
    Typing& t = *m_typing;
    const float s = m_window.uiScale();
    const float zoom = m_model.zoom();
    const Field* field = fieldById(t.field);
    const float w = (t.box.x1 - t.box.x0) * zoom;
    const float h = (t.box.y1 - t.box.y0) * zoom;
    const float ring = 1.5F * s;
    auto card = ui::node({.participatesInLayout = false});
    card->setPosition(t.box.x0 * zoom, t.box.y0 * zoom);
    card->setFrameSize(w, h);
    // Over the words that are there now, and a ring round it.
    auto back = ui::box({.fill = paperSpec(m_paper), .border = colorSpecFromRole(ColorRole::Accent), .borderWidth = ring,
                         .radius = 3.0F * s + ring, .width = w + 2.0F * ring, .height = h + 2.0F * ring});
    back->setParticipatesInLayout(false);
    back->setPosition(-ring, -ring);
    card->addChild(std::move(back));
    const bool lines = field == nullptr || field->has(Field::kLines);
    auto input = ui::input({
        .value = t.text,
        .fontSize = t.size * zoom,
        .controlHeight = h,
        .horizontalPadding = kTypedPad * zoom,
        .passwordMode = field != nullptr && field->has(Field::kPassword),
        .frameVisible = false,
        .fontWeight = field != nullptr && field->bold ? FontWeight::Bold : FontWeight::Normal,
        .minLayoutWidth = 0.0F,
        .textAlign = field != nullptr ? static_cast<TextAlign>(field->align) : TextAlign::Start,
        .onChange =
            [this](const std::string& text) {
              if (!m_typing) {
                return;
              }
              const bool before = typed();
              m_typing->text = text;
              if (m_typing->input != nullptr) {
                m_typing->input->setInvalid(false);
              }
              if (m_typing->field == 0) {
                DeferredCall::callLaterIfAlive(m_alive, [this] { layoutTyping(); });
              }
              if (before != typed()) {
                updateTitle();
              }
            },
        .onSubmit =
            [this](const std::string&) { finishTyping(); },
        .onKeyEvent =
            [this](std::uint32_t sym, std::uint32_t mods) {
              if (!m_typing) {
                return false;
              }
              if (sym == XKB_KEY_Escape) {
                m_typing->field != 0 ? cancelTyping() : finishTyping();
                return true;
              }
              if ((sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) && (mods & (KeyMod::Ctrl | KeyMod::Alt)) == 0) {
                // At once: the next letter is for the next box.
                if (m_typing->field == 0) {
                  finishTyping();
                } else {
                  moveField(m_typing->field, sym == XKB_KEY_Tab && (mods & KeyMod::Shift) == 0);
                }
                return true;
              }
              return false;
            },
        .submitOnFocusLoss = false,
    });
    if (lines) {
      input->setLines(field != nullptr ? Input::Lines::Wrap : Input::Lines::NoWrap);
      input->setLineSpacing(1.0F);
    }
    input->setFontFamily(field != nullptr ? familyOf(field->face) : familyOf(Field::Face::Sans));
    input->setTextColorOverride(resolveColorSpec(m_paper == Paper::White ? fixedColorSpec(rgbHex(field != nullptr ? field->rgb : 0U)) : inkSpec(m_paper)),
                                std::nullopt);
    input->inputArea()->setCapturesTab(true); // Tab goes on in the form, not to the window's buttons
    input->setParticipatesInLayout(false);
    placeInput(*input, lines, w, h, zoom);
    t.input = input.get();
    card->addChild(std::move(input));
    t.card = card.get();
    return card;
  }

  void ViewerWindow::showTyping() {
    const std::size_t page = m_typing->page;
    m_typing->focus = true;
    fillMarks(page);
    if (page < m_markLayers.size() && m_markLayers[page] != nullptr) {
      Node* sheet = m_markLayers[page]->parent();
      m_window.updateInPlace([&](Renderer& renderer) {
        Node* card = sheet->addChild(buildTyping());
        card->layout(renderer);
      });
      if (m_typing->field == 0) {
        layoutTyping();
      }
      m_window.input().setFocus(m_typing->input->inputArea());
      if (!m_typing->text.empty()) {
        m_typing->input->selectAll(); // the next letter replaces what is there
      }
      // A press gives the focus to what is under it once this is done.
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        if (m_typing && m_typing->input != nullptr) {
          m_window.input().setFocus(m_typing->input->inputArea());
        }
      });
    }
    m_window.invalidate();
  }

  void ViewerWindow::layoutTyping() {
    if (!m_typing || m_typing->input == nullptr || m_typing->card == nullptr) {
      return;
    }
    Typing& t = *m_typing;
    const float zoom = m_model.zoom();
    m_window.updateInPlace([&](Renderer& renderer) {
      auto words = ui::label({.text = t.text.empty() ? " " : t.text, .fontSize = t.size * zoom, .fontFamily = familyOf(Field::Face::Sans)});
      words->measure(renderer);
      const auto rows = static_cast<float>(std::ranges::count(t.text, '\n') + 1);
      const float w = std::max(words->width() + (2.0F * kTypedPad + 0.6F * t.size) * zoom, 3.0F * t.size * zoom);
      const float h = (rows * t.size * 1.2F + 2.0F * kTypedPad) * zoom;
      const float ring = 1.5F * m_window.uiScale();
      t.box.x1 = t.box.x0 + w / zoom;
      t.box.y1 = t.box.y0 + h / zoom;
      t.card->setFrameSize(w, h);
      t.card->children().front()->setSize(w + 2.0F * ring, h + 2.0F * ring);
      placeInput(*t.input, true, w, h, zoom);
      t.card->layout(renderer);
    });
  }

  void ViewerWindow::removeTyping() {
    Typing done = std::move(*m_typing);
    m_typing.reset();
    if (done.card != nullptr) {
      std::shared_ptr<Node> removed = done.card->parent()->removeChild(done.card);
      m_window.input().forgetDetached();
      DeferredCall::callLater([removed] {}); // its field can be the caller
    }
    fillMarks(done.page);
    m_window.invalidate();
    updateTitle();
  }

  void ViewerWindow::cancelTyping() {
    if (m_typing) {
      removeTyping();
    }
  }

  void ViewerWindow::finishTyping() {
    if (!m_typing) {
      return;
    }
    if (m_typing->input != nullptr) {
      m_typing->text = m_typing->input->value();
    }
    const Typing done{.page = m_typing->page, .box = m_typing->box, .field = m_typing->field, .mark = m_typing->mark,
                      .size = m_typing->size, .text = m_typing->text, .was = m_typing->was};
    removeTyping();
    if (done.text == done.was) {
      return;
    }
    if (const Field* field = fieldById(done.field)) {
      setField(*field, done.text);
      return;
    }
    const bool empty = done.text.find_first_not_of(" \t\n") == std::string::npos;
    if (empty) {
      if (done.mark != 0) {
        removeMark(done.mark);
      }
      return;
    }
    const std::uint64_t kept = keepInk({.page = done.page, .words = [this, done](Node& layer, float zoom) {
      auto words = ui::label({.text = done.text, .fontSize = done.size * zoom, .fontFamily = familyOf(Field::Face::Sans),
                              .color = inkSpec(m_paper)});
      words->setParticipatesInLayout(false);
      words->setPosition((done.box.x0 + kTypedPad) * zoom, (done.box.y0 + kTypedPad) * zoom);
      layer.addChild(std::move(words));
    }});
    fillMarks(done.page);
    const auto taken = [this, kept](std::uint32_t) { inkTaken(kept); };
    const auto refused = [this, kept](std::uint32_t) {
      inkDropped(kept);
      if (m_toast) {
        m_toast(i18n::tr("viewer.sign.not-filled"), {}, {});
      }
    };
    if (done.mark != 0) {
      change({.msg = {.op = preview::op::AnnotRewrite, .b = done.mark}, .body = {done.text.begin(), done.text.end()}}, taken, refused);
      return;
    }
    const RectF at = toFile(done.page, done.box);
    change({.msg = {.op = preview::op::AnnotAdd, .a = static_cast<std::uint32_t>(done.page), .b = preview::kAnnotText, .c = 0},
            .body = annot::textBody({at.x0, at.y0}, done.size, done.text)},
           taken, refused);
  }

  // Signatures.

  void ViewerWindow::armSignature() {
    if (m_signature) {
      return;
    }
    const auto saved = annot::signatures();
    if (!saved.empty()) {
      m_signature = annot::loadSignature(saved.front());
    }
    if (!m_signature) {
      openSignatures(std::nullopt);
    }
  }

  void ViewerWindow::hoverPage(std::size_t page, float x, float y) {
    if (m_tool != Tool::Sign || !m_signature || m_stamp || page >= m_markLayers.size() || m_markLayers[page] == nullptr) {
      hideGhost();
      return;
    }
    if (m_ghost && m_ghost->page != page) {
      hideGhost();
    }
    if (!m_ghost) {
      m_window.updateInPlace([&](Renderer& renderer) {
        const annot::Signature& sig = *m_signature;
        auto image = ui::image({.fit = ImageFit::Stretch, .opacity = 0.6F});
        image->setParticipatesInLayout(false);
        image->setForegroundTint(inkSpec(m_paper));
        image->setSourceRaw(renderer, sig.pixels.data(), sig.pixels.size(), static_cast<int>(sig.width), static_cast<int>(sig.height),
                            static_cast<int>(sig.width * 4), PixmapFormat::RGBA);
        m_ghost = Ghost{.page = page, .node = image.get()};
        m_markLayers[page]->addChild(std::move(image));
      });
    }
    // Over a box for a signature it is where the press puts it.
    const Field* field = fieldAt(m_fields, page, x, y);
    const RectF box = field != nullptr && field->kind == Field::Kind::Signature
        ? fitted(*m_signature, inside(field->box))
        : fitted(*m_signature, {x - kSignWidth / 2.0F, y - kSignHeight / 2.0F, x + kSignWidth / 2.0F, y + kSignHeight / 2.0F});
    const float zoom = m_model.zoom();
    m_ghost->node->setVisible(field == nullptr || field->kind == Field::Kind::Signature);
    m_ghost->node->setPosition(box.x0 * zoom, box.y0 * zoom);
    m_ghost->node->setSize((box.x1 - box.x0) * zoom, (box.y1 - box.y0) * zoom);
    m_window.invalidate();
  }

  void ViewerWindow::hideGhost() {
    if (m_ghost) {
      (void)m_ghost->node->parent()->removeChild(m_ghost->node);
      m_ghost.reset();
      m_window.invalidate();
    }
  }

  void ViewerWindow::placeSignature(std::size_t page, float x, float y) {
    if (!m_signature) {
      openSignatures(std::nullopt);
      return;
    }
    addSignature(page, fitted(*m_signature, {x - kSignWidth / 2.0F, y - kSignHeight / 2.0F, x + kSignWidth / 2.0F, y + kSignHeight / 2.0F}), true);
  }

  void ViewerWindow::placeSignature(const Field& field) {
    // Another one in the same box takes the first one's place.
    if (field.page < m_marks.size()) {
      for (const Mark& mark : m_marks[field.page].marks) {
        if (mark.kind == preview::kAnnotStamp && mark.area.x0 >= field.box.x0 - 1.0F && mark.area.x1 <= field.box.x1 + 1.0F
            && mark.area.y0 >= field.box.y0 - 1.0F && mark.area.y1 <= field.box.y1 + 1.0F) {
          removeMark(mark.id);
        }
      }
    }
    addSignature(field.page, fitted(*m_signature, inside(field.box)), false);
  }

  void ViewerWindow::addSignature(std::size_t page, const RectF& box, bool grab) {
    const annot::Signature image = annot::turned(*m_signature, -m_model.turns().of(page));
    addMark(page, preview::kAnnotStamp, 0, annot::stampBody(toFile(page, box), image.width, image.height, image.pixels),
            [this, page, box, grab](std::uint32_t id) {
              if (grab) {
                m_stamp = StampFocus{.id = id, .page = page, .at = box, .box = box};
                fillMarks(page);
              }
            });
    setTool(Tool::Type); // one press, one signature
  }

  void ViewerWindow::openSignatures(std::optional<std::uint32_t> field) {
    m_signatures = Signatures{.field = field, .saved = annot::signatures()};
    m_signatures->page = m_signatures->saved.empty() ? Signatures::Page::Draw : Signatures::Page::Choose;
    const auto [width, height] = signaturesSize();
    m_window.openPopover(signaturesAnchor(), width, height, [this](float scale) { return buildSignatures(scale); },
                         field ? AppPopover::Side::Below : AppPopover::Side::Above,
                         [this, alive = std::weak_ptr<bool>(m_alive)](bool open) {
                           if (!open && !alive.expired()) {
                             DeferredCall::callLaterIfAlive(m_alive, [this] {
                               if (!m_window.popoverOpen()) {
                                 m_signatures.reset();
                               }
                               // Closed with none picked: the tool has nothing to put down.
                               if (m_tool == Tool::Sign && !m_signature) {
                                 setTool(Tool::Type);
                               }
                             });
                           }
                         });
  }

  LayoutRect ViewerWindow::signaturesAnchor() const {
    float x = 0.0F;
    float y = 0.0F;
    if (const Field* field = m_signatures && m_signatures->field ? fieldById(*m_signatures->field) : nullptr;
        field != nullptr && field->page < m_markLayers.size() && m_markLayers[field->page] != nullptr) {
      const float zoom = m_model.zoom();
      Node::absolutePosition(m_markLayers[field->page], x, y);
      // The popover lines its right edge up with this; from the box's left edge it hides less of the form.
      return {.x = x + field->box.x0 * zoom, .y = y + field->box.y0 * zoom,
              .width = std::max((field->box.x1 - field->box.x0) * zoom, signaturesSize().first * m_window.uiScale()),
              .height = (field->box.y1 - field->box.y0) * zoom};
    }
    if (const Node* anchor = m_toolSwitch != nullptr ? static_cast<const Node*>(m_toolSwitch) : m_root) {
      Node::absolutePosition(anchor, x, y);
      return {.x = x, .y = y, .width = anchor->width(), .height = anchor->height()};
    }
    return {};
  }

  namespace {
    // The popover's measures, before the ui scale.
    constexpr float kTileWidth = 136.0F;
    constexpr float kTileHeight = 72.0F;
    constexpr float kPadWidth = 380.0F;
    constexpr float kPadHeight = 150.0F;
    constexpr std::size_t kMostTiles = 6;
    const float& pad() { return Tokens::spaceP16; }
    const float& gap() { return Tokens::spaceP12; }
    const float& row() { return Tokens::sizeControlM; }
    const float& headLine() { return Tokens::typeBody.line; }
  } // namespace

  std::pair<float, float> ViewerWindow::signaturesSize() const {
    const float head = pad() + headLine() + gap();
    if (m_signatures->page != Signatures::Page::Choose) {
      const float field = m_signatures->page == Signatures::Page::Type ? row() + gap() : 0.0F;
      const float tall = m_signatures->page == Signatures::Page::Type ? kTileHeight + Tokens::spaceP16 : kPadHeight;
      return {kPadWidth + 2.0F * pad(), head + field + tall + gap() + row() + pad()};
    }
    const std::size_t tiles = std::min(m_signatures->saved.size(), kMostTiles);
    const auto rows = static_cast<float>((tiles + 1) / 2);
    return {2.0F * pad() + 2.0F * kTileWidth + gap(), head + rows * (kTileHeight + gap()) + 2.0F * row() + pad() - Tokens::spaceP8};
  }

  void ViewerWindow::resizeSignatures() {
    // The press that asked is in a control this takes away.
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (m_signatures) {
        const auto [width, height] = signaturesSize();
        m_window.resizePopover(signaturesAnchor(), width, height, AppPopover::Content::Replaced);
      }
    });
  }

  void ViewerWindow::pickSignature(const std::filesystem::path& path) {
    DeferredCall::callLaterIfAlive(m_alive, [this, path] {
      if (!m_signatures || path.empty()) {
        return;
      }
      annot::useSignature(path);
      m_signature = annot::loadSignature(path);
      const auto field = m_signatures->field;
      m_window.closePopover();
      if (!m_signature) {
        return;
      }
      const Field* box = field ? fieldById(*field) : nullptr;
      if (box != nullptr) {
        placeSignature(*box);
      } else {
        setTool(Tool::Sign);
      }
    });
  }

  void ViewerWindow::dropSignature(const std::filesystem::path& path) {
    DeferredCall::callLaterIfAlive(m_alive, [this, path] {
      const auto image = annot::loadSignature(path);
      annot::removeSignature(path);
      m_signature.reset();
      const auto show = [this] {
        if (m_signatures) {
          m_signatures->saved = annot::signatures();
          m_signatures->page = m_signatures->saved.empty() ? Signatures::Page::Draw : Signatures::Page::Choose;
          resizeSignatures();
        }
      };
      show();
      if (m_toast && image) {
        m_toast(i18n::tr("viewer.signature.removed"), i18n::tr("viewer.commands.undo"), [image = *image, show] {
          (void)annot::saveSignature(image);
          show();
        });
      }
    });
  }

  std::unique_ptr<Node> ViewerWindow::buildSignatures(float s) {
    auto panel = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .padding = pad() * s, .fillWidth = true, .fillHeight = true});
    if (!m_signatures) {
      return panel;
    }
    Signatures& now = *m_signatures;
    const auto heading = [&](const char* name) {
      panel->addChild(ui::label({.text = i18n::tr(name), .fontSize = Tokens::typeBody.size * s, .fontWeight = FontWeight::SemiBold,
                                 .color = colorSpecFromRole(ColorRole::Label1), .height = headLine() * s, .maxLines = 1}));
    };
    const ColorSpec ink = colorSpecFromRole(ColorRole::Label1);
    if (now.page == Signatures::Page::Choose) {
      heading("viewer.signature.yours");
      Flex* line = nullptr;
      for (std::size_t i = 0; i < std::min(now.saved.size(), kMostTiles); ++i) {
        if (i % 2 == 0) {
          line = static_cast<Flex*>(panel->addChild(ui::row({.align = FlexAlign::Start, .gap = gap() * s})));
        }
        auto tile = ui::button({.variant = ButtonVariant::Tonal, .tooltip = i18n::tr("viewer.signature.use"),
                                .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = kTileWidth * s, .height = kTileHeight * s,
                                .onClick = [this, path = now.saved[i]] { pickSignature(path); }});
        if (const auto image = annot::loadSignature(now.saved[i])) {
          const float edge = Tokens::spaceP12 * s;
          auto picture = std::make_unique<PictureNode>(kTileWidth * s - 2.0F * edge, kTileHeight * s - 2.0F * edge, ImageFit::Contain);
          picture->show(image->pixels, image->width, image->height, ink);
          picture->setParticipatesInLayout(false);
          picture->setPosition(edge, edge);
          tile->addChild(std::move(picture));
        }
        const float side = Tokens::sizeControlS * s;
        auto away = ui::button({.glyph = std::string("x"), .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                                .tooltip = i18n::tr("viewer.signature.remove"), .radius = side / 2.0F, .width = side, .height = side,
                                .onClick = [this, path = now.saved[i]] { dropSignature(path); }});
        away->setParticipatesInLayout(false);
        away->setPosition(kTileWidth * s - side - Tokens::spaceP2 * s, Tokens::spaceP2 * s);
        away->setSize(side, side);
        auto both = ui::node({.width = kTileWidth * s, .height = kTileHeight * s});
        tile->setParticipatesInLayout(false);
        tile->setSize(kTileWidth * s, kTileHeight * s);
        both->addChild(std::move(tile));
        both->addChild(std::move(away));
        line->addChild(std::move(both));
      }
      auto rows = ui::column({.align = FlexAlign::Stretch, .fillWidth = true});
      const auto action = [&](const char* glyph, const char* name, Signatures::Page page) {
        rows->addChild(ui::button({.text = i18n::tr(name), .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbolInline * s,
                                   .contentAlign = ButtonContentAlign::Start, .variant = ButtonVariant::Ghost,
                                   .radius = Style::scaledRadius(Tokens::radiusR8, s), .height = row() * s, .onClick = [this, page] {
                                     m_signatures->page = page;
                                     resizeSignatures();
                                   }}));
      };
      action("pencil", "viewer.signature.draw-new", Signatures::Page::Draw);
      action("keyboard", "viewer.signature.type-new", Signatures::Page::Type);
      panel->addChild(std::move(rows));
      return panel;
    }

    const bool typing = now.page == Signatures::Page::Type;
    heading(typing ? "viewer.signature.type-title" : "viewer.signature.title");
    PictureNode* picture = nullptr;
    const auto useIt = [this, typing] {
      if (!m_signatures) {
        return;
      }
      const annot::Signature image = typing
          ? annot::typeSignature(m_signatures->name, kSignFamily)
          : annot::trimmed(annot::drawSignature(m_signatures->strokes, static_cast<std::uint32_t>(kPadWidth),
                                                static_cast<std::uint32_t>(kPadHeight), 4.0F));
      pickSignature(annot::saveSignature(image));
    };
    const auto paper = [&](float height) {
      auto box = ui::box({.fill = colorSpecFromRole(ColorRole::Fill1), .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = kPadWidth * s,
                          .height = height * s});
      box->setParticipatesInLayout(false);
      return box;
    };
    if (typing) {
      auto name = ui::input({.value = now.name, .placeholder = i18n::tr("viewer.signature.name"), .fontSize = Tokens::typeBody.size * s,
                             .controlHeight = row() * s, .width = kPadWidth * s,
                             .onChange = [this](const std::string& text) {
                               if (m_signatures) {
                                 m_signatures->name = text;
                                 m_signatures->use->setEnabled(text.find_first_not_of(' ') != std::string::npos);
                                 m_signatures->repaint();
                               }
                             },
                             .onSubmit = [useIt](const std::string&) { useIt(); }, .submitOnFocusLoss = false});
      name->inputArea()->setTabFocusKey(AppPopover::kFocusKey);
      panel->addChild(std::move(name));
      const float tall = kTileHeight + Tokens::spaceP16;
      auto shown = ui::node({.width = kPadWidth * s, .height = tall * s});
      shown->addChild(paper(tall));
      auto image = std::make_unique<PictureNode>((kPadWidth - 48.0F) * s, (tall - 32.0F) * s, ImageFit::Contain);
      image->setPosition(24.0F * s, 16.0F * s);
      image->setParticipatesInLayout(false);
      picture = image.get();
      shown->addChild(std::move(image));
      panel->addChild(std::move(shown));
    } else {
      auto area = ui::inputArea({.cursorShape = ::CursorShape::Crosshair, .focusable = true, .width = kPadWidth * s, .height = kPadHeight * s, .clipChildren = true});
      area->addChild(paper(kPadHeight));
      // Someone who starts to type means to type the name.
      area->setTabFocusKey(AppPopover::kFocusKey);
      area->setOnKeyDown([this, useIt](const InputArea::KeyData& key) {
        if (m_signatures && !m_signatures->strokes.empty() && (key.sym == XKB_KEY_Return || key.sym == XKB_KEY_KP_Enter)) {
          useIt();
          return;
        }
        if (!m_signatures || !m_signatures->strokes.empty() || key.preedit || key.utf32 <= ' ' || key.utf32 == 0x7f
            || (key.modifiers & (KeyMod::Ctrl | KeyMod::Alt)) != 0) {
          return;
        }
        m_signatures->name += StringUtils::utf32ToUtf8(key.utf32);
        if (std::exchange(m_signatures->page, Signatures::Page::Type) != Signatures::Page::Type) {
          resizeSignatures();
        }
      });
      auto image = std::make_unique<PictureNode>(kPadWidth * s, kPadHeight * s, ImageFit::Stretch);
      image->setParticipatesInLayout(false);
      picture = image.get();
      area->addChild(std::move(image));
      area->setOnPress([this, s](const InputArea::PointerData& d) {
        if (d.button != BTN_LEFT || !m_signatures) {
          return;
        }
        m_signatures->drawing = d.pressed;
        if (d.pressed) {
          m_signatures->strokes.push_back({{d.localX / s, d.localY / s}});
          m_signatures->use->setEnabled(true);
          m_signatures->repaint();
        }
      });
      area->setOnCancel([this] {
        if (m_signatures) {
          m_signatures->drawing = false;
        }
      });
      area->setOnMotion([this, s](const InputArea::PointerData& d) {
        if (m_signatures && m_signatures->drawing && !m_signatures->strokes.empty() && m_signatures->strokes.back().size() < 4096) {
          m_signatures->strokes.back().push_back({d.localX / s, d.localY / s});
          m_signatures->repaint();
        }
      });
      panel->addChild(std::move(area));
    }
    now.repaint = [this, picture, typing, ink, s] {
      annot::Signature image;
      if (!typing) {
        image = annot::drawSignature(m_signatures->strokes, static_cast<std::uint32_t>(kPadWidth), static_cast<std::uint32_t>(kPadHeight), s);
      } else if (!m_signatures->name.empty()) {
        image = annot::typeSignature(m_signatures->name, kSignFamily);
      }
      picture->show(std::move(image.pixels), image.width, image.height, ink);
      m_window.invalidatePopover();
    };
    auto buttons = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .width = kPadWidth * s});
    if (!typing) {
      buttons->addChild(ui::button({.text = i18n::tr("viewer.signature.clear"), .variant = ButtonVariant::Ghost, .height = row() * s, .onClick = [this] {
        if (m_signatures) {
          m_signatures->strokes.clear();
          m_signatures->use->setEnabled(false);
          m_signatures->repaint();
        }
      }}));
    }
    if (now.saved.empty()) {
      // The first one can be typed too.
      buttons->addChild(ui::button({.text = i18n::tr(typing ? "viewer.signature.draw-instead" : "viewer.signature.type-instead"), .variant = ButtonVariant::Ghost,
                                    .height = row() * s, .onClick = [this, typing] {
                                      m_signatures->page = typing ? Signatures::Page::Draw : Signatures::Page::Type;
                                      resizeSignatures();
                                    }}));
    }
    buttons->addChild(ui::row({.flexGrow = 1.0F}));
    if (!now.saved.empty()) {
      buttons->addChild(ui::button({.text = i18n::tr("common.actions.cancel"), .variant = ButtonVariant::Ghost, .height = row() * s, .onClick = [this] {
        m_signatures->page = Signatures::Page::Choose;
        resizeSignatures();
      }}));
    }
    const bool ready = typing ? !now.name.empty() : !now.strokes.empty();
    buttons->addChild(ui::button({.out = &now.use, .text = i18n::tr("viewer.signature.use"), .enabled = ready, .variant = ButtonVariant::Primary,
                                  .height = row() * s, .onClick = useIt}));
    panel->addChild(std::move(buttons));
    if (ready) {
      now.repaint();
    }
    return panel;
  }

} // namespace viewer
