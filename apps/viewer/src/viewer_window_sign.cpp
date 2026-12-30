#include "viewer_window.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "picture_node.h"
#include "protocols/async_file_writer.h"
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
#include <cstring>
#include <linux/input-event-codes.h>
#include <pango/pangocairo.h>
#include <strings.h>
#include <xkbcommon/xkbcommon-keysyms.h>

// The word Sign: forms, words typed anywhere on a page, ticks and signatures.
namespace viewer {

  using namespace std::string_view_literals;

  namespace {
    constexpr Logger kLog("viewer");
    constexpr float kTypedPad = 2.0F;   // points the helper keeps free around typed words
    constexpr float kTickSize = 15.0F;
    constexpr const char* kTick = "✓";
    constexpr float kSignWidth = 150.0F; // points: a signature fits in this box
    constexpr float kSignHeight = 52.0F;

    // `done` gets the saved file on the loop, empty when it could not be written.
    void saveOffLoop(annot::Signature image, std::function<void(const std::filesystem::path&)> done) {
      const auto saved = std::make_shared<std::filesystem::path>();
      andromeda::runFileOpAsync(
          [saved, image = std::move(image)] {
            *saved = annot::saveSignature(image);
            return !saved->empty();
          },
          [saved, done = std::move(done)](bool) { done(*saved); }
      );
    }

    // The field keeps room of its own round its words; this puts them where the page will show them.
    void placeInput(Input& input, bool lines, float w, float h, float zoom) {
      constexpr float kBeside = 3.0F;
      const float above = lines ? Style::spaceSm - kTypedPad * zoom : 0.0F;
      input.setPosition(-kBeside, -above);
      input.setControlHeight(h + 2.0F * above);
      input.setSize(w + 2.0F * kBeside, h + 2.0F * above);
    }
    constexpr const char* kSignFamily = "Z003, URW Chancery L, Dancing Script, cursive, serif";

    // Between the baselines of typed words, in their size, as andromeda-preview/pdf/src/text.rs sets them.
    float lineOf(std::string_view text) {
      for (std::size_t i = 0; i + 2 < text.size(); ++i) {
        // U+0590 to U+109F: letters with marks above and below, and Arabic and Hebrew.
        const auto a = static_cast<unsigned char>(text[i]);
        const auto b = static_cast<unsigned char>(text[i + 1]);
        if ((a >= 0xD6 && a <= 0xDF) || a == 0xE0 || (a == 0xE1 && b < 0x82)) {
          return 1.35F;
        }
      }
      return 1.15F;
    }

    TextFont fontOf(const annot::Look& look) {
      return {.weight = look.bold ? FontWeight::Bold : FontWeight::Normal, .family = look.family};
    }

    const std::vector<std::string>& families() { return typeFamilies(); }
    const std::vector<std::string>& listFamilies() {
      static const std::vector<std::string> all = [] {
        std::vector<std::string> out;
        PangoFontFamily** list = nullptr;
        int count = 0;
        pango_font_map_list_families(pango_cairo_font_map_get_default(), &list, &count);
        for (int i = 0; i < count; ++i) {
          const std::string_view name = pango_font_family_get_name(list[i]);
          // One font of each script comes with most systems, and the matching picks it when it is needed.
          const bool script = name.starts_with("Noto ") && name != "Noto Sans" && name != "Noto Serif" && !name.ends_with(" Devanagari");
          // Pictures instead of letters, and names that stand for another font.
          constexpr std::array kNotForWords{"D050000L"sv, "Standard Symbols PS"sv, "Sans"sv, "Serif"sv, "Monospace"sv, "System-ui"sv,
                                            "Cursive"sv, "Fantasy"sv};
          if (!script && !name.starts_with('.') && !std::ranges::contains(kNotForWords, name)) {
            out.emplace_back(name);
          }
        }
        g_free(list);
        std::ranges::sort(out, [](const std::string& a, const std::string& b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
        return out;
      }();
      return all;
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

  const std::vector<std::string>& typeFamilies() { return listFamilies(); }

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
      showPlaces();
      if (m_formMaker) {
        m_formMaker->fieldsRead();
      }
      refreshMarks();
      refreshFilled();
    });
  }

  void ViewerWindow::refreshFilled() {
    if (lookingForPlaces()) {
      return; // the count is not to run
    }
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
    if (field.kind == Field::Kind::Signature && !field.value.empty()) {
      return true; // sealed
    }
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
    if (m_tool == Tool::Form && m_formMaker) {
      m_formMaker->build(layer, page);
      return;
    }
    if (m_tool != Tool::Select && wordOf(m_tool) != Word::Sign) {
      return;
    }
    const float s = m_window.uiScale();
    const float zoom = m_model.zoom();
    for (const Field& f : m_fields) {
      if (f.page != page || !f.open() || (f.kind == Field::Kind::Signature && !f.value.empty())) {
        continue; // a sealed one takes nothing more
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
        auto words = ui::label({.text = value, .fontSize = sizeFor(field) * zoom, .fontFamily = field.family.c_str(),
                                .color = m_paper == Paper::White ? fixedColorSpec(rgbHex(field.rgb)) : inkSpec(m_paper),
                                .width = w - 2.0F * kTypedPad * zoom, .height = h, .maxLines = 1,
                                .textAlign = static_cast<TextAlign>(field.align)});
        words->setParticipatesInLayout(false);
        words->setPosition((field.box.x0 + kTypedPad) * zoom, field.box.y0 * zoom);
        layer.addChild(std::move(words));
      }});
    }
    if (field.place()) {
      const std::size_t page = field.page;
      fillPlace(field, value, kept);
      if (kept != 0) {
        fillMarks(page);
      }
      return;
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
    if (field.place() && beingMade(field)) {
      return; // on its way
    }
    switch (field.kind) {
    case Field::Kind::Text: beginTyping(field); break;
    case Field::Kind::Check:
    case Field::Kind::Radio: setField(field, field.value.empty() ? "x" : ""); break;
    case Field::Kind::Choice:
    case Field::Kind::List: openChoices(field); break;
    case Field::Kind::Signature:
      if (field.value.empty()) {
        openSignatures(field.id);
      } else {
        showSealAt(field.page, field.box);
      }
      break;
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
    if (m_shapeFocus && m_shapeFocus->id != 0 && (event.sym == XKB_KEY_Delete || event.sym == XKB_KEY_BackSpace)) {
      removeMark(m_shapeFocus->id);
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
    const annot::Point at = toFile(page, annot::Point{x - kTickSize * 0.45F, y + kTickSize * 0.31F});
    addMark(page, preview::kAnnotText, 0x000000, annot::textBody(at, {.size = kTickSize}, kTick));
  }

  void ViewerWindow::Picked::apply(annot::Look& look) const {
    if (family) {
      look.family = *family;
      look.font = 0;
    }
    look.size = size.value_or(look.size);
    look.rgb = rgb.value_or(look.rgb);
    if (bold && *bold != look.bold) {
      look.bold = *bold;
      look.font = 0; // the file's font has one weight
    }
  }

  void ViewerWindow::beginTyping(const Field& field) {
    finishTyping();
    m_fieldFocus = 0;
    m_typing = Typing{.page = field.page, .box = field.box, .field = field.id, .text = field.value, .was = field.value};
    m_typing->look = {.size = sizeFor(field), .rgb = field.rgb, .bold = field.bold, .family = field.family};
    showTyping();
  }

  void ViewerWindow::beginTyping(std::size_t page, const annot::Point& at) {
    finishTyping();
    const annot::Point there = toFile(page, at);
    std::vector<std::uint8_t> payload(2 * sizeof(float));
    std::memcpy(payload.data(), &there, payload.size());
    m_helper->request({.op = preview::op::TypeAt, .a = static_cast<std::uint32_t>(page)}, std::move(payload),
                      [this, page, at, ask = ++m_typeAsk, generation = m_generation](const preview::HelperReply& reply) {
                        if (generation != m_generation || ask != m_typeAsk || m_tool != Tool::Type) {
                          return;
                        }
                        std::optional<annot::LineLook> line;
                        if (reply.msg.op == preview::op::TypeReply && reply.data != nullptr) {
                          line = annot::readLook(reply.data->bytes());
                        }
                        finishTyping();
                        annot::Look look = line ? line->look : annot::Look{};
                        m_picked.apply(look);
                        m_typing = Typing{.page = page, .look = look};
                        // On the line that is there; else the press is where the middle of the letters comes.
                        const bool upright = m_model.turns().of(page) == 0;
                        m_typing->baseline = upright && line && line->baseline ? *line->baseline : at.y + look.size * 0.35F;
                        m_typing->box = {at.x - kTypedPad, at.y, at.x, at.y};
                        kLog.debug("words on page {} are {} pt in #{:06x}{}", page + 1, look.size, look.rgb, m_picked.any() ? ", picked" : "");
                        showTyping();
                      });
  }

  void ViewerWindow::beginTyping(std::size_t page, const Mark& mark) {
    m_helper->request({.op = preview::op::AnnotText, .b = mark.id},
                      [this, page, mark, ask = ++m_typeAsk, generation = m_generation](const preview::HelperReply& reply) {
                        if (generation != m_generation || ask != m_typeAsk || reply.msg.op != preview::op::AnnotTextReply
                            || reply.data == nullptr || std::uint64_t{reply.msg.a} + reply.msg.b > reply.data->bytes().size()) {
                          return;
                        }
                        finishTyping();
                        const auto bytes = reply.data->bytes().first(reply.msg.a);
                        const std::string text(bytes.begin(), bytes.end());
                        const auto line = annot::readLook(reply.data->bytes().subspan(reply.msg.a + reply.msg.b));
                        const annot::Look look = line ? line->look : annot::Look{};
                        m_typing = Typing{.page = page, .box = mark.area, .mark = mark.id, .look = look, .before = look,
                                          .text = text, .was = text};
                        const bool upright = m_model.turns().of(page) == 0;
                        m_typing->baseline = upright && line && line->baseline ? *line->baseline
                                                                             : mark.area.y0 + kTypedPad + look.size * (lineOf(text) - 0.22F);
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
        .fontSize = t.look.size * zoom,
        .controlHeight = h,
        .horizontalPadding = kTypedPad * zoom,
        .passwordMode = field != nullptr && field->has(Field::kPassword),
        .frameVisible = false,
        .fontWeight = t.look.bold ? FontWeight::Bold : FontWeight::Normal,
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
    input->setFontFamily(t.look.family);
    input->setTextColorOverride(resolveColorSpec(m_paper == Paper::White ? fixedColorSpec(rgbHex(t.look.rgb)) : inkSpec(m_paper)),
                                std::nullopt);
    input->inputArea()->setCapturesTab(true); // Tab goes on in the form, not to the window's buttons
    input->setParticipatesInLayout(false);
    placeInput(*input, lines, w, h, zoom);
    t.input = input.get();
    card->addChild(std::move(input));
    if (field == nullptr) {
      // Beside the words, on what floats over the page: another font, size or colour.
      const float side = Tokens::sizeControlS * s;
      auto under = ui::box({.fill = colorSpecFromRole(ColorRole::Popover), .border = colorSpecFromRole(ColorRole::Separator),
                            .borderWidth = std::max(1.0F, 0.5F * s), .radius = side / 2.0F, .width = side, .height = side});
      under->setParticipatesInLayout(false);
      t.otherBack = card->addChild(std::move(under));
      auto other = ui::button({.out = &t.other, .text = "Aa", .fontSize = Tokens::typeFootnote.size * s, .variant = ButtonVariant::Ghost,
                               .tooltip = i18n::tr("viewer.type.look"), .paddingH = 0.0F, .radius = side / 2.0F, .width = side, .height = side,
                               .onClick = [this] { typeMenu(); }});
      other->setParticipatesInLayout(false);
      card->addChild(std::move(other));
      card->setHitTestOutset({.right = 2.0F * side, .bottom = side});
    }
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
      if (!m_typing->text.empty() && !std::exchange(m_typing->keep, false)) {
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
      const float s = m_window.uiScale();
      const float size = t.look.size * zoom;
      const float line = size * lineOf(t.text);
      const TextMetrics letters = renderer.measureFont(size, fontOf(t.look));
      const float spacing = line / std::max(1.0F, letters.bottom - letters.top);
      auto words = ui::label({.text = t.text.empty() ? "X" : t.text, .fontSize = size, .fontFamily = t.look.family.c_str()});
      words->setFontWeight(t.look.bold ? FontWeight::Bold : FontWeight::Normal);
      words->setLineSpacing(spacing);
      words->measure(renderer);
      const auto rows = static_cast<float>(std::ranges::count(t.text, '\n') + 1);
      const float pad = kTypedPad * zoom;
      const float w = std::max((t.text.empty() ? 0.0F : words->width()) + 2.0F * pad + 0.6F * size, 3.0F * size);
      const float h = rows * line + 2.0F * pad;
      const float ring = 1.5F * s;
      const float above = line - 0.22F * size + pad; // from the top of the box to the first baseline
      t.box.x1 = t.box.x0 + w / zoom;
      t.box.y0 = t.baseline - above / zoom;
      t.box.y1 = t.box.y0 + h / zoom;
      t.card->setPosition(t.box.x0 * zoom, t.box.y0 * zoom);
      t.card->setFrameSize(w, h);
      t.card->children().front()->setSize(w + 2.0F * ring, h + 2.0F * ring);
      t.input->setLineSpacing(spacing);
      placeInput(*t.input, true, w, h, zoom);
      // Fonts differ in the room they want: none of it is to scroll.
      const float room = words->height() + 2.0F * Style::spaceSm + size;
      t.input->setControlHeight(room);
      t.input->setSize(t.input->width(), room);
      // The line of the field stands on the baseline the page gets.
      t.input->setPosition(t.input->x(), above - words->baselineOffset() - Style::spaceSm);
      if (t.other != nullptr) {
        t.other->setPosition(w + ring + Tokens::spaceP8 * s, (std::min(h, line + 2.0F * pad) - t.other->height()) / 2.0F);
        t.otherBack->setPosition(t.other->x(), t.other->y());
      }
      t.card->layout(renderer);
    });
  }

  void ViewerWindow::typeMenu() {
    if (!m_typing || m_typing->other == nullptr) {
      return;
    }
    enum : std::int32_t { kLikePage = 1, kBold, kSizes = 100, kInks = 200, kFamilies = 1000 };
    static constexpr std::array kSizeList{8, 9, 10, 11, 12, 14, 16, 18, 24, 36};
    struct TypedInk {
      std::uint32_t rgb;
      const char* name;
    };
    static constexpr std::array kInkList{TypedInk{0x000000, "black"}, TypedInk{0x1A3A8F, "blue"}, TypedInk{0xB3261E, "red"},
                                         TypedInk{0x1E6B3A, "green"}};
    const annot::Look& now = m_typing->look;
    const std::string family = now.family.substr(0, now.family.find(','));
    std::vector<ContextMenuControlEntry> fonts;
    for (std::size_t i = 0; i < families().size(); ++i) {
      fonts.push_back({.id = kFamilies + static_cast<std::int32_t>(i), .label = families()[i], .radio = true,
                       .toggleState = families()[i] == family ? 1 : 0});
    }
    std::vector<ContextMenuControlEntry> sizes;
    for (std::size_t i = 0; i < kSizeList.size(); ++i) {
      sizes.push_back({.id = kSizes + static_cast<std::int32_t>(i), .label = std::to_string(kSizeList[i]), .radio = true,
                       .toggleState = std::abs(now.size - static_cast<float>(kSizeList[i])) < 0.3F ? 1 : 0});
    }
    std::vector<ContextMenuControlEntry> inks;
    for (std::size_t i = 0; i < kInkList.size(); ++i) {
      inks.push_back({.id = kInks + static_cast<std::int32_t>(i), .label = i18n::tr("viewer.type." + std::string(kInkList[i].name)),
                      .radio = true, .toggleState = now.rgb == kInkList[i].rgb ? 1 : 0});
    }
    std::vector<ContextMenuControlEntry> entries;
    entries.push_back({.id = kLikePage, .label = i18n::tr("viewer.type.like-page"), .checkmark = true, .toggleState = m_picked.any() ? 0 : 1});
    entries.push_back({.separator = true});
    entries.push_back({.label = i18n::tr("viewer.type.font"), .hasSubmenu = true, .children = std::move(fonts)});
    entries.push_back({.label = i18n::tr("viewer.type.size"), .hasSubmenu = true, .children = std::move(sizes)});
    entries.push_back({.label = i18n::tr("viewer.type.color"), .hasSubmenu = true, .children = std::move(inks)});
    entries.push_back({.id = kBold, .label = i18n::tr("viewer.type.bold"), .checkmark = true, .toggleState = now.bold ? 1 : 0});
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(m_typing->other, 0.0F, m_typing->other->height(), x, y);
    m_window.openContextMenu(std::move(entries), x, y,
                             [this, alive = std::weak_ptr<bool>(m_alive), page = m_typing->page, mark = m_typing->mark](std::int32_t pick) {
      if (alive.expired() || !m_typing || m_typing->field != 0 || m_typing->page != page || m_typing->mark != mark) {
        return;
      }
      if (m_typing->input != nullptr) {
        m_typing->text = m_typing->input->value();
      }
      const auto from = [&](std::int32_t first, std::size_t count) {
        return pick >= first && static_cast<std::size_t>(pick - first) < count;
      };
      if (pick == kLikePage) {
        m_picked = {};
      } else if (pick == kBold) {
        m_picked.bold = !m_typing->look.bold;
      } else if (from(kFamilies, families().size())) {
        m_picked.family = families()[static_cast<std::size_t>(pick - kFamilies)];
      } else if (from(kSizes, kSizeList.size())) {
        m_picked.size = static_cast<float>(kSizeList[static_cast<std::size_t>(pick - kSizes)]);
      } else if (from(kInks, kInkList.size())) {
        m_picked.rgb = kInkList[static_cast<std::size_t>(pick - kInks)].rgb;
      } else {
        return;
      }
      if (pick == kLikePage) {
        // As the page has it at this place.
        const annot::Point there = toFile(page, annot::Point{m_typing->box.x0 + kTypedPad, m_typing->baseline - m_typing->look.size * 0.35F});
        std::vector<std::uint8_t> payload(2 * sizeof(float));
        std::memcpy(payload.data(), &there, payload.size());
        m_helper->request({.op = preview::op::TypeAt, .a = static_cast<std::uint32_t>(page)}, std::move(payload),
                          [this, mark, generation = m_generation](const preview::HelperReply& reply) {
                            const auto line = generation == m_generation && reply.msg.op == preview::op::TypeReply && reply.data != nullptr
                                ? annot::readLook(reply.data->bytes()) : std::nullopt;
                            if (line && m_typing && m_typing->field == 0 && m_typing->mark == mark) {
                              restyle(line->look);
                            }
                          });
        return;
      }
      annot::Look look = m_typing->look;
      m_picked.apply(look);
      restyle(look);
    }, AppWindow::ContextMenuOrigin::PopupButton);
  }

  void ViewerWindow::restyle(const annot::Look& look) {
    Typing& t = *m_typing;
    if (t.input != nullptr) {
      t.text = t.input->value();
    }
    t.look = look;
    if (t.card != nullptr) {
      std::shared_ptr<Node> old = t.card->parent()->removeChild(t.card);
      m_window.input().forgetDetached();
      DeferredCall::callLater([old] {});
      t.card = nullptr;
      t.input = nullptr;
      t.other = nullptr;
    }
    t.keep = true;
    showTyping();
    updateTitle();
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
                      .look = m_typing->look, .baseline = m_typing->baseline, .text = m_typing->text, .was = m_typing->was};
    const bool restyled = this->restyled();
    removeTyping();
    if (done.text == done.was && !restyled) {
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
    const auto label = [this, done](float zoom) {
      auto words = ui::label({.text = done.text, .fontSize = done.look.size * zoom, .fontFamily = done.look.family.c_str(),
                              .color = m_paper == Paper::White ? fixedColorSpec(rgbHex(done.look.rgb)) : inkSpec(m_paper)});
      words->setFontWeight(done.look.bold ? FontWeight::Bold : FontWeight::Normal);
      return words;
    };
    float above = 0.0F; // from the top of the label to its first baseline, in points
    m_window.updateInPlace([&](Renderer& renderer) {
      auto words = label(m_model.zoom());
      words->measure(renderer);
      above = words->baselineOffset() / m_model.zoom();
    });
    const std::uint64_t kept = keepInk({.page = done.page, .words = [done, label, above](Node& layer, float zoom) {
      auto words = label(zoom);
      words->setParticipatesInLayout(false);
      words->setPosition((done.box.x0 + kTypedPad) * zoom, (done.baseline - above) * zoom);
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
      std::vector<std::uint8_t> body = annot::lookBytes(done.look);
      body.insert(body.end(), done.text.begin(), done.text.end());
      change({.msg = {.op = preview::op::AnnotRewrite, .b = done.mark, .c = 1}, .body = std::move(body)}, taken, refused);
      return;
    }
    const annot::Point at = toFile(done.page, annot::Point{done.box.x0 + kTypedPad, done.baseline});
    change({.msg = {.op = preview::op::AnnotAdd, .a = static_cast<std::uint32_t>(done.page), .b = preview::kAnnotText, .c = done.look.rgb},
            .body = annot::textBody(at, done.look, done.text)},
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
    if (hiding()) {
      const annot::Point at = toFile(page, annot::Point{x, y});
      if (m_hideDrag) {
        m_hideView->leave();
      } else {
        m_hideView->hover(page, at.x, at.y);
      }
    }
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

  void ViewerWindow::openSignatures(std::optional<std::uint32_t> field, bool sealing) {
    m_signatures = Signatures{.field = field, .saved = annot::signatures()};
    m_signatures->page = sealing ? Signatures::Page::Seal : m_signatures->saved.empty() ? Signatures::Page::Draw : Signatures::Page::Choose;
    const auto [width, height] = signaturesSize();
    m_window.openPopover(signaturesAnchor(), width, height, [this](float scale) { return buildSignatures(scale); },
                         field ? AppPopover::Side::Below : AppPopover::Side::Above,
                         [this, alive = std::weak_ptr<bool>(m_alive)](bool open) {
                           if (!open && !alive.expired()) {
                             DeferredCall::callLaterIfAlive(m_alive, [this] {
                               if (!m_window.popoverOpen()) {
                                 m_signatures.reset();
                                 if (m_sealView && !m_sealView->busy()) {
                                   m_sealView.reset(); // and the password with it
                                 }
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
    constexpr float kSealRow = 52.0F;
    const float& pad() { return Tokens::spaceP16; }
    const float& gap() { return Tokens::spaceP12; }
    const float& row() { return Tokens::sizeControlM; }
    const float& headLine() { return Tokens::typeBody.line; }
  } // namespace

  std::pair<float, float> ViewerWindow::signaturesSize() const {
    if (m_signatures->page == Signatures::Page::Seal && m_sealView) {
      return m_sealView->size();
    }
    const float head = pad() + headLine() + gap();
    if (m_signatures->page != Signatures::Page::Choose) {
      const float field = m_signatures->page == Signatures::Page::Type ? row() + gap() : 0.0F;
      const float tall = m_signatures->page == Signatures::Page::Type ? kTileHeight + Tokens::spaceP16 : kPadHeight;
      const float seal = m_signatures->saved.empty() ? 2.0F * gap() + 1.0F + kSealRow - Tokens::spaceP8 : 0.0F;
      return {kPadWidth + 2.0F * pad(), head + field + tall + gap() + row() + seal + pad()};
    }
    const std::size_t tiles = std::min(m_signatures->saved.size(), kMostTiles);
    const auto rows = static_cast<float>((tiles + 1) / 2);
    return {2.0F * pad() + 2.0F * kTileWidth + gap(), head + rows * (kTileHeight + gap()) + 2.0F * row() + gap() + 1.0F + kSealRow + pad() - Tokens::spaceP8};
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
        m_toast(i18n::tr("viewer.signature.removed"), i18n::tr("viewer.commands.undo"),
                [this, image = *image, show] { restoreSignature(image, show); });
      }
    });
  }

  void ViewerWindow::restoreSignature(const annot::Signature& image, const std::function<void()>& shown) {
    saveOffLoop(image, [this, image, shown, alive = std::weak_ptr<bool>(m_alive)](const std::filesystem::path& saved) {
      if (alive.expired()) {
        return;
      }
      if (!saved.empty()) {
        shown();
      } else if (m_toast) {
        m_toast(i18n::tr("viewer.signature.not-saved"), i18n::tr("viewer.commands.undo"),
                [this, image, shown] { restoreSignature(image, shown); });
      }
    });
  }

  std::unique_ptr<Node> ViewerWindow::buildSignatures(float s) {
    auto panel = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .padding = pad() * s, .fillWidth = true, .fillHeight = true});
    if (!m_signatures) {
      return panel;
    }
    Signatures& now = *m_signatures;
    if (now.page == Signatures::Page::Seal && m_sealView) {
      return m_sealView->build(s);
    }
    const auto heading = [&](const char* name) {
      panel->addChild(ui::label({.text = i18n::tr(name), .fontSize = Tokens::typeBody.size * s, .fontWeight = FontWeight::SemiBold,
                                 .color = colorSpecFromRole(ColorRole::Label1), .height = headLine() * s, .maxLines = 1}));
    };
    // Under every way to a signature: the way to a certificate.
    const auto sealRow = [&](float across) {
      const float wide = across * s;
      panel->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .width = wide, .height = std::max(1.0F, 0.5F * s)}));
      auto seal = ui::button({.variant = ButtonVariant::Ghost, .padding = 0.0F, .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = wide,
                              .height = kSealRow * s, .onClick = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] {
                                if (m_signatures) {
                                  beginSeal(m_signatures->field);
                                }
                              }); }});
      auto inner = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .paddingH = gap() * s, .width = wide, .height = kSealRow * s});
      inner->addChild(ui::glyph({.glyph = std::string("certificate"), .glyphSize = Tokens::sizeSymbolInline * s, .color = colorSpecFromRole(ColorRole::Label1)}));
      const auto say = [&](const char* text, float size, ColorRole color) {
        return ui::label({.text = i18n::tr(text), .fontSize = size * s, .color = colorSpecFromRole(color),
                          .maxWidth = wide - (2.0F * gap() + Tokens::sizeSymbolInline + Tokens::spaceP8) * s, .maxLines = 1, .ellipsize = TextEllipsize::End});
      };
      inner->addChild(ui::column({.align = FlexAlign::Start}, say("viewer.seal.title", Tokens::typeBody.size, ColorRole::Label1),
                                 say("viewer.seal.about", Tokens::typeFootnote.size, ColorRole::Label2)));
      inner->setHitTestVisible(false);
      seal->addChild(std::move(inner));
      panel->addChild(std::move(seal));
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
      sealRow(2.0F * kTileWidth + gap());
      return panel;
    }

    const bool typing = now.page == Signatures::Page::Type;
    heading(typing ? "viewer.signature.type-title" : "viewer.signature.title");
    PictureNode* picture = nullptr;
    const auto useIt = [this, typing] {
      if (!m_signatures || m_signatures->saving) {
        return;
      }
      const annot::Signature image = typing
          ? annot::typeSignature(m_signatures->name, kSignFamily)
          : annot::trimmed(annot::drawSignature(m_signatures->strokes, static_cast<std::uint32_t>(kPadWidth),
                                                static_cast<std::uint32_t>(kPadHeight), 4.0F));
      m_signatures->saving = true;
      saveOffLoop(image, [this, empty = image.pixels.empty(), alive = std::weak_ptr<bool>(m_alive)](
                             const std::filesystem::path& saved
                         ) {
        if (alive.expired()) {
          return;
        }
        if (m_signatures) {
          m_signatures->saving = false;
        }
        if (saved.empty() && !empty && m_toast) {
          m_toast(i18n::tr("viewer.signature.not-saved"), {}, {});
        }
        pickSignature(saved);
      });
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
    if (now.saved.empty()) {
      sealRow(kPadWidth);
    }
    if (ready) {
      now.repaint();
    }
    return panel;
  }

} // namespace viewer
