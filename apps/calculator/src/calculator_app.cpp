#include "calculator_app.h"

#include "calculator/evaluation_locale.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/text_clipboard.h"
#include "expression_edit.h"
#include "dbus/caller.h"
#include "dbus/session_bus.h"
#include "dbus/reply_log.h"
#include "i18n/i18n.h"
#include "platform/display.h"
#include "platform/input_events.h"
#include "render/scene/accessible.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <ctime>
#include <initializer_list>
#include <limits>
#include <stdexcept>

namespace {
  using namespace desk_calc;
  constexpr Logger kLog("calculator");
  // The key of the kind's name, and its units.
  constexpr std::array categories{
    std::pair{"kind.length", "m km mi ft"}, std::pair{"kind.mass", "g kg lb oz"}, std::pair{"kind.temperature", "°C °F K"},
    std::pair{"kind.area", "m² km² ha acre"}, std::pair{"kind.volume", "L mL gal"}, std::pair{"kind.speed", "km/h m/s mph"},
    std::pair{"kind.time", "s min h day"}, std::pair{"kind.data", "B kB MB MiB Gb"},
    std::pair{"kind.energy", "J kJ kcal kWh"}, std::pair{"kind.pressure", "Pa bar atm psi"},
    std::pair{"kind.angle", "deg rad"}, std::pair{"kind.currency", "USD EUR NPR GBP JPY"},
  };

  constexpr auto kCompactWidth = 320U;
  constexpr auto kHeight = 556U;
  constexpr auto kMediumWidth = 600U;
  constexpr auto kWideWidth = 1180U;
  constexpr auto kHistoryWidth = 240.0F;

  std::string tr(std::string_view key) { return i18n::tr("calculator." + std::string(key)); }

  std::unique_ptr<Flex> column(float gap = 0.0F) {
    auto content = std::make_unique<Flex>();
    content->setDirection(FlexDirection::Vertical);
    content->setAlign(FlexAlign::Stretch);
    content->setGap(gap);
    return content;
  }

  std::unique_ptr<Flex> row(float gap = 0.0F) {
    auto content = std::make_unique<Flex>();
    content->setAlign(FlexAlign::Center);
    content->setGap(gap);
    return content;
  }

  std::unique_ptr<Label> label(std::string text, float size, ColorRole color = ColorRole::Label2) {
    auto value = std::make_unique<Label>();
    value->setText(text);
    value->setFontSize(size);
    value->setColor(colorSpecFromRole(color));
    value->setMaxLines(1);
    return value;
  }

  enum class Face : std::uint8_t { Digit, Function, Edit, Operator, Equals, Layer };

  std::unique_ptr<Button> button(std::string text, std::string accessible, Face face, float scale,
                                 std::function<void()> click) {
    auto b = std::make_unique<Button>();
    b->setText(text);
    b->setTooltip(accessible);
    b->setOnClick(std::move(click));
    b->setTabStop(true);
    b->setControlHeight(Tokens::sizeControlXl * scale);
    const bool major = face == Face::Digit || face == Face::Operator || face == Face::Equals;
    const auto keySize = major ? Tokens::typeTitle1.size : (face == Face::Edit ? Tokens::typeTitle3.size : Tokens::typeBody.size);
    b->setFontSize(keySize * scale);
    if (major && b->label()) {
      b->label()->setFontWeight(FontWeight::SemiBold);
    }
    b->setRadius(Style::scaledRadius(Tokens::sizeControlXl * 0.5F, scale));
    b->setPadding(0.0F, Tokens::spaceP4 * scale);

    const auto variant = face == Face::Equals ? ButtonVariant::Primary
        : face == Face::Layer ? ButtonVariant::Outline : ButtonVariant::Ghost;
    b->setVariant(variant);
    auto palette = Button::defaultPalette(variant);
    if (face == Face::Digit) {
      palette.normal.bg = colorSpecFromRole(ColorRole::Fill2);
      palette.hover.bg = palette.pressed.bg = colorSpecFromRole(ColorRole::Fill3);
    }
    if (face == Face::Layer) {
      palette.normal.bg = clearColorSpec();
      palette.normal.border = colorSpecFromRole(ColorRole::Accent, Tokens::componentPhoneChipTint);
    }
    if (face == Face::Operator || face == Face::Layer) {
      palette.normal.label = colorSpecFromRole(ColorRole::AccentText);
      palette.hover.label = palette.normal.label;
      palette.pressed.label = palette.normal.label;
    }
    b->setCustomPalette(std::move(palette));
    if (!accessible.empty()) {
      auto info = *b->accessible();
      info.name = std::move(accessible);
      b->setAccessible(info);
    }
    return b;
  }

  std::string concise(std::string_view value, std::size_t length = 120) {
    if (value.size() <= length) {
      return std::string(value);
    }
    while ((static_cast<unsigned char>(value[length]) & 0xc0U) == 0x80U) {
      --length;
    }
    return std::string(value.substr(0, length)) + "…";
  }

  const std::string& decimalPoint() {
    static const EvaluationLocale locale("");
    return locale.decimal();
  }

  std::string localizeResult(std::string_view value) {
    const auto& decimal = decimalPoint();
    std::string local;
    for (char c : value) {
      if (c == '.') {
        local += decimal;
      } else {
        local += c;
      }
    }
    return local;
  }

  std::string shortDate(std::int64_t time) {
    const auto date = static_cast<std::time_t>(time);
    std::tm tm{};
    if (localtime_r(&date, &tm) == nullptr) {
      return {};
    }
    char buffer[64]{};
    std::strftime(buffer, sizeof(buffer), "%x", &tm);
    return buffer;
  }

  class HistoryRow final : public Flex {
  public:
    HistoryRow() {
      setDirection(FlexDirection::Vertical);
      setAlign(FlexAlign::Stretch);
      heading = static_cast<Label*>(addChild(label({}, Style::fontSizeCaption, ColorRole::Label2)));
      auto line = row();
      auto entry = button({}, {}, Face::Function, 1.0F, {});
      entry->setContentAlign(ButtonContentAlign::Start);
      entry->setMinWidth(0.0F);
      entry->setFlexGrow(1.0F);
      main = static_cast<Button*>(line->addChild(std::move(entry)));
      extra = static_cast<Button*>(line->addChild(button("⋯", tr("history"), Face::Edit, 1.0F, {})));
      addChild(std::move(line));
    }
    Label* heading = nullptr;
    Button* main = nullptr;
    Button* extra = nullptr;
  };
} // namespace

CalculatorApp::CalculatorApp()
    : DeskApp({.id = wire::kClient, .name = "Calculator", .sharedGl = false}),
      m_history(StateStore::pathFor(wire::kClient).parent_path() / "history.json") {
  i18n::Service::instance().addDomain("calculator", ANDROMEDA_TRANSLATIONS_DIR);
}

CalculatorApp::~CalculatorApp() { destroyWindows(); }

void CalculatorApp::startup() {
  SessionBus* session = bus();
  if (session) {
    auto& connection = session->connection();
    // DeskApp can run alone after a failed Activate, but Shell1 only accepts calculations from the name owner.
    if (!isNameOwner(connection, wire::kClient, connection.getUniqueName())) {
      if (nameHasOwner(connection, wire::kClient)) {
        throw std::runtime_error("Another Calculator is running. Wait for its window to respond, then try again.");
      }
      throw std::runtime_error("Calculator closed during launch. Open Calculator again.");
    }
  }
  registerCommands();
  m_history.onChanged([this] {
    filterHistory();
    updateTape();
  });
  m_history.load();
  if (session) {
    try {
      m_proxy = sdbus::createProxy(session->connection(), sdbus::ServiceName{wire::kService}, sdbus::ObjectPath{wire::kPath});
      m_shellWatch = NameOwnerWatch::name(session->connection(), wire::kService,
          [this](const std::string&, const std::string&, const std::string& name) {
            m_calculatorPresent = !name.empty();
            m_openCommit = 0;
            if (m_calculatorPresent && !m_text.empty()) {
              m_committing = false;
              submit(false);
            } else if (!m_calculatorPresent) {
              ++m_generation;
              m_committing = false;
              m_addMemory = false;
              m_result.status = Status::Missing;
              updateReadout();
            }
          });
    } catch (const sdbus::Error&) {
      m_proxy.reset();
    }
  }
}

AppWindow& CalculatorApp::createWindow() {
  auto& window = addWindow({
      .appId = info().id, .title = tr("title"), .width = kCompactWidth, .height = kHeight,
      .minWidth = 280, .minHeight = 300, .material = AppWindow::Material::Glass,
      .contentFollowsSize = true,
  });
  m_window = &window;
  m_showing = true;
  window.setContentBuilder([this](Renderer& renderer, float width, float height) {
    return buildContent(renderer, width, height);
  });
  window.setHeaderAccessoryBuilder([this] {
    const auto scale = m_window->uiScale();
    auto tools = row(Tokens::spaceP4 * scale);
    auto command = [&](std::string text, std::string accessible, std::string id) {
      auto control = button(std::move(text), std::move(accessible), Face::Function, scale,
          [this, id = std::move(id)] { commands().run(id); });
      control->setControlHeight(Tokens::sizeControlM * scale);
      return control;
    };
    auto history = command("", tr("history"), "calculator.history");
    history->setGlyph("history");
    tools->addChild(std::move(history));
    auto expand = command("", tr("expand"), "calculator.resize");
    expand->setGlyph("maximize");
    tools->addChild(std::move(expand));
    return tools;
  });
  window.setHeaderAccessoryWidths([](Renderer&) {
    return AppWindow::HeaderAccessoryWidths{.floor = Tokens::sizeControlM * 2, .keep = Tokens::sizeControlM * 2};
  });
  window.setContentFocus([this] { focusExpression(); });
  window.setLayoutCallback([this] {
    if (m_input && m_window && m_sheet == Sheet::None && m_window->input().focusedArea() == nullptr) {
      focusExpression();
    }
  });
  window.setFirstKeyHandler([this](const KeyboardEvent& key) {
    if (!key.pressed || m_sheet != Sheet::None) {
      return false;
    }
    if (key.sym == XKB_KEY_Tab && key.modifiers == 0 && m_layout < 3 && m_input
        && m_window->input().focusedArea() == m_input->inputArea()) {
      return commands().run("calculator.layer");
    }
    if (!key.preedit && key.utf32 >= 32 && key.utf32 < 127 && !(key.modifiers & (KeyMod::Ctrl | KeyMod::Alt))
        && m_input && m_window->input().focusedArea() == m_input->inputArea()) {
      prepareInsert(static_cast<char>(key.utf32));
    }
    if (key.sym == XKB_KEY_KP_Enter && m_input && m_window->input().focusedArea() == m_input->inputArea()) {
      return commands().run("calculator.evaluate");
    }
    return false;
  });
  return window;
}

void CalculatorApp::windowClosed(AppWindow& window) {
  if (&window == m_window) {
    cancel();
    m_rateCall.cancel();
    m_showing = false;
    m_window = nullptr;
    m_input = nullptr;
    m_preview = m_note = m_bases = m_readoutTitle = m_expressionHint = nullptr;
    m_search = nullptr;
    m_tapeValue = nullptr;
    m_tape = m_bits = m_word = m_sign = m_angle = m_ops = nullptr;
    m_conversion.fill(nullptr);
    m_alternatives = m_settings = nullptr;
    m_sheet = Sheet::None;
    m_list = nullptr;
  }
}

void CalculatorApp::registerCommands() {
  auto add = [this](std::string id, std::string_view text, std::string group, std::uint32_t key,
                    std::uint32_t mods, std::function<void()> run, std::optional<KeyChord> alternate = {}) {
    commands().add({.id = "calculator." + id, .label = tr(text), .group = std::move(group),
        .shortcut = key == 0 ? std::nullopt : std::optional<KeyChord>{KeyChord{key, mods}},
        .run = std::move(run), .alternate = alternate});
  };
  add("evaluate", "calculate", "Edit", XKB_KEY_Return, 0, [this] { submit(true); });
  add("clear", "clear", "Edit", XKB_KEY_Escape, 0, [this] { clear(); });
  add("copy", "copy", "Edit", XKB_KEY_c, KeyMod::Ctrl, [this] { copyResult(); });
  add("paste", "paste", "Edit", XKB_KEY_v, KeyMod::Ctrl, [this] { paste(); });
  add("backspace", "backspace", "Edit", 0, 0, [this] { deleteBack(); });
  add("previous", "previous", "Go", XKB_KEY_Up, 0, [this] { recall(1); });
  add("next", "next", "Go", XKB_KEY_Down, 0, [this] { recall(-1); });
  add("layer", "layers", "View", XKB_KEY_l, KeyMod::Ctrl, [this] { cycleLayer(); });
  add("history", "history", "View", XKB_KEY_h, KeyMod::Ctrl, [this] {
    if (m_layout == 3 && m_search && m_window) {
      if (m_window->input().focusedArea() == m_search->inputArea()) {
        focusExpression();
      } else {
        m_window->input().setFocus(m_search->inputArea());
      }
      return;
    }
    setSheet(m_sheet == Sheet::History ? Sheet::None : Sheet::History);
  });
  add("resize", "expand", "Window", 0, 0, [this] { resizePreset(); });
  add("units", "unitpicker", "Edit", 0, 0, [this] { setSheet(Sheet::Units); });
}

void CalculatorApp::focusExpression() {
  if (m_window && m_input && m_sheet == Sheet::None) {
    m_window->input().setFocus(m_input->inputArea());
  }
}

void CalculatorApp::rememberSelection() {
  if (m_input) {
    const auto edit = m_input->textInputState();
    m_caret = static_cast<std::size_t>(edit.cursor);
    m_anchor = static_cast<std::size_t>(edit.anchor);
  }
}

void CalculatorApp::inputChanged() {
  if (!m_input) {
    return;
  }
  m_text = m_input->value();
  rememberSelection();
  m_committed = false;
  m_recalled = 0;
  cancel();
  if (!m_text.starts_with(m_integerSeed)) {
    m_integerSeed.clear();
  }
  if (m_text.empty()) {
    m_result = {};
    m_integerSeed.clear();
    updateReadout();
  } else {
    submit(false);
  }
}

void CalculatorApp::cancel() {
  ++m_generation;
  m_call.cancel();
  cancelOpenCommit();
  m_committing = false;
  m_addMemory = false;
}

// A commit the app stopped waiting for (its call timed out) can still hold the shell's gate against previews.
void CalculatorApp::cancelOpenCommit() {
  const auto sequence = std::exchange(m_openCommit, 0);
  if (m_proxy && sequence != 0) {
    try {
      m_proxy->callMethodAsync(wire::kCancel).onInterface(wire::kService).withArguments(sequence)
          .uponReplyInvoke(logReply(kLog, wire::kCancel, ReplyFailure::Debug));
    } catch (const sdbus::Error&) {
    }
  }
}

bool CalculatorApp::integerKeypad() const {
  return (m_layout == 1 && m_compact == Layer::Integer) || (m_layout == 2 && m_extra == Layer::Integer);
}

void CalculatorApp::clear() {
  if (!m_input) {
    return;
  }
  m_input->setValue({});
  inputChanged();
  focusExpression();
}

void CalculatorApp::prepareInsert(char first) {
  if (!m_committed || m_input->hasSelection() || m_input->caret() != m_input->value().size()) {
    return;
  }
  if (std::string_view("+-*/^!% ").contains(first)) {
    m_integerSeed = localizeResult(m_result.value);
    m_input->setValue(m_integerSeed);
    if (m_result.bases.empty()) {
      m_integerSeed.clear();
    }
  } else {
    m_input->selectAll();
    m_integerSeed.clear();
  }
}

void CalculatorApp::insertHexDigit(char digit) {
  if (!m_input) {
    return;
  }
  const auto edit = m_input->textInputState();
  const bool replacing = m_committed && !m_input->hasSelection() && m_input->caret() == m_input->value().size();
  const auto at = replacing ? std::size_t{0} : static_cast<std::size_t>(std::min(edit.cursor, edit.anchor));
  insert(calculator_edit::hexDigit(replacing ? std::string_view{} : std::string_view(m_input->value()), at, digit));
}

void CalculatorApp::insert(std::string text) {
  if (!m_input || text.empty()) {
    return;
  }
  prepareInsert(text.front());
  m_input->textInputApplyEdit({.commitText = std::move(text), .hasCommitText = true});
  focusExpression();
}

void CalculatorApp::deleteBack() {
  if (!m_input || m_input->value().empty()) {
    return;
  }
  auto start = m_input->caret();
  const auto text = m_input->value();
  if (!m_input->hasSelection() && start > 0) {
    auto before = start - 1;
    while (before > 0 && (static_cast<unsigned char>(text[before]) & 0xc0U) == 0x80U) {
      --before;
    }
    m_input->selectRange(before, start);
  }
  m_input->textInputApplyEdit({.commitText = "", .hasCommitText = true});
  focusExpression();
}

void CalculatorApp::negate() {
  if (!m_input || m_input->value().empty()) {
    insert("-");
    return;
  }
  m_input->setValue(calculator_edit::negated(m_input->value()));
  inputChanged();
  focusExpression();
}

void CalculatorApp::parentheses() {
  if (!m_input) {
    return;
  }
  const auto before = std::string_view(m_input->value()).substr(0, m_input->caret());
  insert(std::ranges::count(before, '(') > std::ranges::count(before, ')') ? ")" : "(");
}

void CalculatorApp::cycleLayer() {
  if (m_layout == 1) {
    m_compact = static_cast<Layer>((static_cast<unsigned>(m_compact) + 1) % 3);
  } else if (m_layout == 2) {
    m_extra = m_extra == Layer::Scientific ? Layer::Integer : Layer::Scientific;
  }
  rebuildView();
}

void CalculatorApp::resizePreset() {
  if (m_window) {
    const auto width = m_layout == 1 ? kMediumWidth : m_layout == 2 ? kWideWidth : kCompactWidth;
    (void)m_window->requestSize(width, kHeight);
  }
}

void CalculatorApp::settingsChanged() {
  cancel();
  if (m_committed && m_input) {
    m_committed = false;
    m_input->setValue(m_text);
  }
  submit(false);
  rebuildView();
}

void CalculatorApp::submit(bool commit) {
  if (m_text.empty() || m_committing) {
    return;
  }
  if (!m_proxy || !m_calculatorPresent) {
    m_addMemory = false;
    m_result.status = Status::Missing;
    updateReadout();
    return;
  }

  const bool memory = m_addMemory;
  m_call.cancel();
  cancelOpenCommit();
  Request request = m_request;
  request.integerContext = integerKeypad() || (!m_integerSeed.empty() && m_text.starts_with(m_integerSeed));
  request.expression = m_committed && !commit ? localizeResult(m_result.value) : m_text;
  if (memory && !m_memory.empty()) {
    request.expression = "(" + request.expression + ")+" + localizeResult(m_memory);
  }
  request.sequence = ++m_generation;
  request.commit = commit;
  m_committing = commit;
  if (commit) {
    m_openCommit = request.sequence;
  }
  try {
    m_call = m_proxy->callMethodAsync(wire::kEvaluate).onInterface(wire::kService).withTimeout(kReplyWait)
        .withArguments(wire::encode(request)).uponReplyInvoke(
            [this, request, memory](std::optional<sdbus::Error> error, const wire::Output& reply) {
              const bool timeout = error && (error->getName() == "org.freedesktop.DBus.Error.NoReply"
                  || error->getName() == "org.freedesktop.DBus.Error.Timeout");
              if (request.commit && request.sequence == m_openCommit && !timeout) {
                m_openCommit = 0;
              }
              if (request.sequence != m_generation) {
                return;
              }
              m_committing = false;
              m_addMemory = false;
              if (error) {
                m_result.status = timeout ? Status::Timeout : Status::Missing;
                updateReadout();
                return;
              }
              auto result = wire::decode(reply);
              if (result.status == Status::Incomplete) {
                if (m_result.status != Status::Success) {
                  m_result = std::move(result);
                }
                updateReadout();
                return;
              }
              if (memory && result.status == Status::Success) {
                m_memory = std::move(result.value);
                return;
              }
              if (m_committed && result.status != Status::Success) {
                m_result.status = result.status;
                updateReadout();
                return;
              }
              m_result = std::move(result);
              if (m_result.status == Status::Success && request.commit && m_input) {
                m_history.append(request, m_result.value);
                m_committed = true;
                m_input->setValue(m_result.display);
                rememberSelection();
              }
              updateReadout();
              maybeRefreshRates();
            });
  } catch (const sdbus::Error&) {
    m_committing = false;
    m_result.status = Status::Missing;
  }
  updateReadout();
}

void CalculatorApp::copyResult() {
  if (TextClipboard* clipboard = Input::textClipboard(); clipboard && m_result.status == Status::Success) {
    clipboard->setClipboardText(localizeResult(m_result.value));
  }
}

void CalculatorApp::paste() {
  if (auto* clipboard = Input::textClipboard(); clipboard && m_window) {
    clipboard->requestClipboardText([this, alive = m_window->aliveToken(), at = m_generation](std::optional<std::string> text) {
      if (!alive.expired() && at == m_generation && text) {
        insert(std::move(*text));
      }
    });
  }
}

void CalculatorApp::recall(int offset) {
  if (!m_input) {
    return;
  }
  const auto& history = m_history.entries();
  const auto next = static_cast<std::size_t>(std::clamp(
      static_cast<int>(m_recalled) + offset, 0, static_cast<int>(history.size())));
  if (next == m_recalled) {
    return;
  }
  if (m_recalled == 0) {
    rememberSelection();
    m_draft = m_request;
    m_draft.expression = m_input->value();
    m_draftCaret = m_caret;
    m_draftAnchor = m_anchor;
    m_draftSeed = m_integerSeed;
  }
  m_request = next > 0 ? history[history.size() - next]->settings : m_draft;
  m_integerSeed = next == 0 ? m_draftSeed : m_request.integerContext ? m_request.expression : std::string{};
  m_request.integerContext = false;
  m_input->setValue(m_request.expression);
  if (next == 0) {
    m_input->selectRange(m_draftAnchor, m_draftCaret);
  }
  inputChanged();
  m_recalled = next;
}

void CalculatorApp::useHistory(const CalculatorHistory::Entry& entry, bool expression) {
  auto value = expression ? entry.settings.expression : localizeResult(entry.value);
  if (m_sheet == Sheet::History) {
    setSheet(Sheet::None);
  }
  insert(std::move(value));
}

void CalculatorApp::useUnit(std::string_view unit) {
  if (unit.empty() || !m_input) {
    return;
  }
  if (const auto to = m_text.rfind(" to "); to != std::string::npos) {
    m_input->setValue(m_text.substr(0, to) + " to " + std::string(unit));
    inputChanged();
    focusExpression();
  } else {
    insert(" to " + std::string(unit));
  }
}

void CalculatorApp::filterHistory() {
  m_visibleHistory.clear();
  m_sections.clear();
  const auto now = std::time(nullptr);
  std::tm midnight{};
  localtime_r(&now, &midnight);
  midnight.tm_sec = midnight.tm_min = midnight.tm_hour = 0;
  midnight.tm_isdst = -1;
  const auto today = std::mktime(&midnight);
  --midnight.tm_mday;
  midnight.tm_isdst = -1;
  const auto yesterday = std::mktime(&midnight);
  unsigned last = 0;
  for (bool pinned : {true, false}) {
    for (auto i = m_history.entries().rbegin(); i != m_history.entries().rend(); ++i) {
      if ((*i)->pinned == pinned && (m_historyFilter.empty() || (*i)->settings.expression.contains(m_historyFilter)
          || (*i)->value.contains(m_historyFilter))) {
        const unsigned section = pinned ? 1 : (*i)->timestamp >= today ? 2 : (*i)->timestamp >= yesterday ? 3 : 4;
        m_sections.push_back(section == last ? 0 : section);
        last = section;
        m_visibleHistory.push_back(*i);
      }
    }
  }
  if (m_list) {
    m_list->notifyDataChanged();
  }
  if (m_history.entries().empty()) {
    m_recalled = 0;
  }
}

void CalculatorApp::updateTape() {
  if (!m_tape) {
    return;
  }
  auto& entries = m_history.entries();
  m_tape->setVisible(!entries.empty());
  if (!entries.empty()) {
    const auto& entry = *entries.back();
    m_tape->setText(concise(entry.settings.expression, 48));
    m_tapeValue->setText(localizeResult(concise(entry.value, 24)));
  } else {
    m_tape->setText({});
    m_tapeValue->setText({});
  }
}

void CalculatorApp::setSheet(Sheet sheet) {
  if (!m_window) {
    return;
  }
  const bool restoreSidebar = m_layout == 3 && m_sheet == Sheet::History;
  m_sheet = sheet;
  if (sheet == Sheet::None) {
    if (m_layout < 3 || restoreSidebar) {
      m_list = nullptr;
      m_search = nullptr;
    }
    m_window->dismissSheet();
    if (restoreSidebar) {
      rebuildView();
    }
    DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] { focusExpression(); });
    return;
  }
  m_window->presentSheet([this, sheet](float scale) {
    return sheet == Sheet::History ? buildHistory(scale, true) : buildPicker(scale, sheet);
  }, [this] { setSheet(Sheet::None); });
}

void CalculatorApp::updateReadout() {
  if (!m_preview || !m_note || !m_bases || !m_bits || !m_readoutTitle || !m_expressionHint || !m_showing) {
    return;
  }
  const auto status = m_result.status;
  m_expressionHint->setVisible(m_committed);
  m_expressionHint->setText(m_text);
  m_input->setCaretShown(!m_committed);
  const bool preview = !m_committed && !m_text.empty() && status == Status::Success;
  m_preview->setVisible(preview);
  m_preview->setText(preview ? m_result.display : std::string{});
  std::string note;
  if (status == Status::Timeout) {
    note = tr("timeout");
  } else if (status == Status::Missing) {
    note = tr("missing");
  } else if (status == Status::Invalid && !m_text.empty()) {
    note = tr("error");
  } else if (status == Status::UnknownCurrency) {
    note = tr("currency");
  } else if (status == Status::IncompatibleUnits) {
    note = tr("units");
  } else if (status == Status::NoRates) {
    note = tr("norates");
  } else if (status == Status::NeedsCommit) {
    note = tr("random");
  } else if (status == Status::Busy) {
    note = tr("busy");
  } else if (m_result.overflow) {
    note = tr("wrap");
  } else if (m_result.rateDate > 0) {
    const auto date = shortDate(m_result.rateDate);
    note = std::time(nullptr) - m_result.rateDate > 7 * 86400 ? i18n::tr("calculator.stalerates", "date", date)
                                                             : i18n::tr("calculator.rates", "date", date);
  }
  m_note->setText(note);
  m_note->setVisible(!note.empty());

  const bool integer = status == Status::Success && m_result.bases.size() == 4;
  const bool conversion = !m_result.unit.empty() && !integer;
  m_readoutTitle->setText(tr(integer ? "integer" : conversion ? "conversion" : "calculation"));
  const bool integerLayer = integerKeypad();
  const bool trig = m_text.contains("sin") || m_text.contains("cos") || m_text.contains("tan");
  const bool angle = trig || (m_layout == 1 && m_compact == Layer::Scientific)
      || (m_layout == 2 && m_extra == Layer::Scientific && !conversion && !integer);
  const bool word = integer || integerLayer;
  m_settings->setVisible(angle || word);
  m_angle->setVisible(angle && !word);
  m_angle->setText(m_request.angle == Angle::Degrees ? "DEG" : "RAD");
  m_word->setVisible(word);
  m_word->setText(std::to_string(m_request.wordSize));
  m_sign->setVisible(word);
  m_sign->setText(m_request.signedWord ? tr("signed") : tr("unsigned"));
  m_ops->setVisible(integerLayer && !integer);
  m_bases->setVisible(integer);
  std::array<std::string_view, 2> units{};
  if (conversion) {
    const auto target = std::string_view(m_result.unit);
    if (m_result.rateDate > 0 || status == Status::NoRates) {
      units = target == "EUR" ? std::array<std::string_view, 2>{"USD", "GBP"} : std::array<std::string_view, 2>{"EUR", "NPR"};
    } else {
      for (const auto& [name, choices] : categories) {
        std::string_view list(choices);
        bool matches = false;
        std::size_t count = 0;
        while (!list.empty()) {
          const auto space = list.find(' ');
          const auto unit = list.substr(0, space);
          if (unit == target) {
            matches = true;
          } else if (count < units.size()) {
            units[count++] = unit;
          }
          list.remove_prefix(space == std::string_view::npos ? list.size() : space + 1);
        }
        if (matches) {
          break;
        }
        units = {};
      }
    }
  }
  m_alternatives->setVisible(!units[0].empty());
  for (std::size_t i = 0; i < m_conversion.size(); ++i) {
    auto* chip = m_conversion[i];
    if (!chip) {
      continue;
    }
    chip->setVisible(!units[i].empty());
    chip->setText(units[i]);
    chip->setOnClick([this, unit = std::string(units[i])] { useUnit(unit); });
  }

  m_bits->setVisible(integer);
  if (integer) {
    auto baseLabel = [&](std::size_t index, std::string_view radix, std::string_view title) {
      return (m_result.unit == radix ? "•" : "") + std::string(title) + " " + m_result.bases[index];
    };
    m_bases->setText(baseLabel(1, "16", "HEX") + "   " + baseLabel(2, "8", "OCT") + "   " + baseLabel(3, "2", "BIN"));
  } else {
    m_bases->setText({});
  }
}

void CalculatorApp::rebuildView() {
  if (m_window) {
    rememberSelection();
    m_window->requestRebuild();
  }
}

std::unique_ptr<Node> CalculatorApp::buildContent(Renderer&, float width, float height) {
  m_scale = m_window->uiScale();
  const auto scale = m_scale;
  m_list = nullptr;
  m_search = nullptr;
  const float logical = width / scale;
  m_layout = logical >= kWideWidth ? 3 : logical >= kMediumWidth ? 2 : 1;

  auto root = row(Tokens::spaceP12 * scale);
  root->setAlign(FlexAlign::Stretch);
  root->setPadding(0.0F, Tokens::spaceP4 * scale, Tokens::spaceP8 * scale, Tokens::spaceP4 * scale);
  root->setSize(width, height);
  auto scroller = std::make_unique<ScrollView>();
  scroller->setContentScale(scale);
  scroller->setViewportPaddingV(0);
  scroller->setViewportPaddingH(Tokens::spaceP4 * scale);
  scroller->setScrollbarAutoHide(true);
  scroller->setFlexGrow(1.0F);
  scroller->setMinWidth(0.0F);
  auto* body = scroller->content();
  body->setGap(Tokens::spaceP12 * scale);
  body->setAlign(FlexAlign::Stretch);

  auto face = column(Tokens::spaceP4 * scale);
  face->setCardStyle(scale);
  face->setFill(colorSpecFromRole(ColorRole::Fill1));
  face->setMinHeight((Tokens::sizeControlXl * 4.0F + Tokens::spaceP16) * scale);
  face->setPadding(Tokens::spaceP12 * scale);
  auto top = row(Tokens::spaceP4 * scale);
  top->setFillWidth(true);
  const bool conversion = !m_result.unit.empty() && m_result.bases.empty();
  auto title = label(tr(conversion ? "conversion" : "calculation"), Style::fontSizeMini * scale, ColorRole::AccentText);
  title->setFlexGrow(1.0F);
  title->setFontFamily(std::string(Tokens::fontMono));
  m_readoutTitle = title.get();
  top->addChild(std::move(title));
  auto tool = [&](std::string text, std::string name, std::function<void()> action) {
    auto b = button(std::move(text), std::move(name), Face::Function, scale, std::move(action));
    b->setControlHeight(Tokens::sizeControlS * scale);
    return b;
  };
  auto backspace = tool("", tr("backspace"), [this] { commands().run("calculator.backspace"); });
  backspace->setGlyph("backspace");
  top->addChild(std::move(backspace));
  face->addChild(std::move(top));

  m_tape = nullptr;
  m_tapeValue = nullptr;
  if (m_layout < 3) {
    auto tape = button("", tr("usevalue"), Face::Function, scale, [this] {
      if (!m_history.entries().empty()) {
        useHistory(*m_history.entries().back(), (loop().display().keyboardModifiers() & KeyMod::Alt) != 0);
      }
    });
    tape->setContentAlign(ButtonContentAlign::Start);
    tape->setControlHeight(Tokens::sizeControlS * scale);
    tape->setMinWidth(0.0F);
    tape->label()->setFontFamily(std::string(Tokens::fontMono));
    tape->setJustify(FlexJustify::SpaceBetween);
    auto amount = label({}, Tokens::typeBody.size * scale, ColorRole::Label1);
    amount->setFontFamily(std::string(Tokens::fontMono));
    amount->setTextAlign(TextAlign::End);
    amount->setMaxWidth(Tokens::sizeControlL * scale * 3.0F);
    m_tapeValue = static_cast<Label*>(tape->addChild(std::move(amount)));
    m_tape = static_cast<Button*>(face->addChild(std::move(tape)));
    updateTape();
  }

  auto context = row(Tokens::spaceP4 * scale);
  context->setFillWidth(true);
  auto setting = [&](std::string text, std::string name, std::function<void()> action) {
    return static_cast<Button*>(context->addChild(tool(std::move(text), std::move(name), std::move(action))));
  };
  m_angle = setting("DEG", tr("angle"), [this] {
    m_request.angle = m_request.angle == Angle::Degrees ? Angle::Radians : Angle::Degrees;
    settingsChanged();
  });
  m_word = setting("", tr("wordsize"), [this] {
    m_request.wordSize = m_request.wordSize == 64 ? 8 : static_cast<std::uint8_t>(m_request.wordSize * 2);
    settingsChanged();
  });
  m_sign = setting("", tr("signedness"), [this] {
    m_request.signedWord = !m_request.signedWord;
    settingsChanged();
  });
  m_bits = setting(tr("bits"), tr("editbits"), [this] { setSheet(Sheet::Bits); });
  m_ops = setting(tr("operators"), tr("moreoperators"), [this] { setSheet(Sheet::Bits); });
  m_settings = static_cast<Flex*>(face->addChild(std::move(context)));

  auto expressionHint = label({}, Style::fontSizeCaption * scale);
  expressionHint->setTextAlign(TextAlign::End);
  expressionHint->setFontFamily(std::string(Tokens::fontMono));
  m_expressionHint = expressionHint.get();
  face->addChild(std::move(expressionHint));
  auto expression = std::make_unique<Input>();
  m_input = expression.get();
  expression->setFrameVisible(false);
  expression->setCaretShown(true);
  expression->setMinLayoutWidth(0.0F);
  expression->setControlHeight(Tokens::sizeControlL * scale);
  expression->setFontSize(Tokens::typeDisplay.size * scale);
  expression->setHorizontalPadding(0);
  expression->setTextAlign(TextAlign::End);
  expression->setFontWeight(FontWeight::SemiBold);
  expression->setOnFocusLoss([this] { rememberSelection(); });
  expression->inputArea()->setTabFocusKey("calculator.expression");
  expression->setClearButtonEnabled(false);
  expression->setPlaceholder("0");
  expression->setValue(m_committed ? m_result.display : m_text);
  expression->selectRange(m_anchor, m_caret);
  auto role = *expression->accessible();
  role.name = tr("expression");
  expression->setAccessible(role);
  expression->setOnChange([this](const std::string&) { inputChanged(); });
  expression->setOnSubmit([this](const std::string&) { commands().run("calculator.evaluate"); });
  expression->setOnKeyEvent([this](std::uint32_t sym, std::uint32_t mods) {
    if (sym == XKB_KEY_Escape || sym == XKB_KEY_Up || sym == XKB_KEY_Down
        || (mods == KeyMod::Ctrl && (sym == XKB_KEY_c || sym == XKB_KEY_v || sym == XKB_KEY_l || sym == XKB_KEY_h))) {
      return commands().handleKey(sym, mods);
    }
    return false;
  });
  face->addChild(std::move(expression));

  auto preview = label({}, Style::fontSizeTitle * scale, ColorRole::Label1);
  preview->setTextAlign(TextAlign::End);
  m_preview = preview.get();
  face->addChild(std::move(preview));
  auto alternatives = row(Tokens::spaceP4 * scale);
  alternatives->setJustify(FlexJustify::End);
  m_alternatives = alternatives.get();
  for (auto& chip : m_conversion) {
    auto visual = tool("", tr("unitpicker"), {});
    visual->setVariant(ButtonVariant::Tonal);
    chip = visual.get();
    alternatives->addChild(std::move(visual));
  }
  face->addChild(std::move(alternatives));
  auto note = label({}, Style::fontSizeMini * scale);
  note->setTextAlign(TextAlign::End);
  m_note = note.get();
  face->addChild(std::move(note));
  auto bases = label({}, Style::fontSizeMini * scale, ColorRole::AccentText);
  m_bases = bases.get();
  face->addChild(std::move(bases));
  body->addChild(std::move(face));

  auto pads = row(Tokens::spaceP12 * scale);
  pads->setAlign(FlexAlign::Start);
  if (m_layout == 1) {
    buildPad(*pads, m_compact, scale, true);
  } else if (m_layout == 2) {
    buildPad(*pads, m_extra, scale, true);
    buildPad(*pads, Layer::Basic, scale, false);
  } else {
    buildPad(*pads, Layer::Integer, scale, false);
    buildPad(*pads, Layer::Scientific, scale, false);
    buildPad(*pads, Layer::Basic, scale, false);
  }
  body->addChild(std::move(pads));
  root->addChild(std::move(scroller));
  if (m_layout == 3 && m_sheet != Sheet::History) {
    root->addChild(buildHistory(scale, false));
  }
  updateReadout();
  return root;
}

void CalculatorApp::buildPad(Flex& parent, Layer layer, float scale, bool hasLayerKey) {
  struct Key {
    std::string_view icon;
    std::string_view value;
    Face face = Face::Function;
  };
  const auto action = [](std::string_view icon, std::string_view value, Face face = Face::Edit) {
    return Key{icon, value, face};
  };
  std::vector<Key> keys;
  const auto decimal = decimalPoint();
  if (layer == Layer::Basic) {
    keys = {action("AC", "clear"), action("( )", "paren"), action("%", "%"), {"÷", "/", Face::Operator},
        {"7","7",Face::Digit},{"8","8",Face::Digit},{"9","9",Face::Digit},{"×","*",Face::Operator},
        {"4","4",Face::Digit},{"5","5",Face::Digit},{"6","6",Face::Digit},{"−","-",Face::Operator},
        {"1","1",Face::Digit},{"2","2",Face::Digit},{"3","3",Face::Digit},{"+","+",Face::Operator},
        hasLayerKey ? Key{"f(x) ›","layer",Face::Layer} : Key{"0","0",Face::Digit},
        hasLayerKey ? Key{"0","0",Face::Digit} : Key{decimal,decimal,Face::Digit},
        hasLayerKey ? Key{decimal,decimal,Face::Digit} : Key{"⌫","backspace",Face::Edit},
        {"=","evaluate",Face::Equals}};
  } else if (layer == Layer::Scientific) {
    const auto trig = [this](std::string_view normal, std::string_view inverse, std::string_view hyperbolic) {
      return std::array{normal, inverse, hyperbolic}[static_cast<std::size_t>(m_second)];
    };
    const auto append = [](std::string_view name) {
      return name == "sin" ? "sin(" : name == "cos" ? "cos(" : name == "tan" ? "tan("
          : name == "asin" ? "asin(" : name == "acos" ? "acos(" : name == "atan" ? "atan("
          : name == "sinh" ? "sinh(" : name == "cosh" ? "cosh(" : "tanh(";
    };
    const auto sine = trig("sin","asin","sinh");
    const auto cosine = trig("cos","acos","cosh");
    const auto tangent = trig("tan","atan","tanh");
    keys = {{m_second == 2 ? "hyp" : "2nd","second"}, {sine,append(sine)}, {cosine,append(cosine)}, {tangent,append(tangent)},
        {"x²","^2"},{"xʸ","^"},{"ln","ln("},{"log","log("},
        {m_second == 0 ? "√" : "∛",m_second == 0 ? "sqrt(" : "cbrt("},{"π","pi"},{"e","e"},{"x!","!"},
        {"1/x","reciprocal"},{"MR","memory-recall"},
        {m_second == 0 ? "M+" : "MC",m_second == 0 ? "memory-add" : "memory-clear"},{"unit","units"},
        hasLayerKey ? Key{"Prog ›","layer",Face::Layer} : Key{"EE","e"},
        hasLayerKey ? (m_second == 0 ? Key{"EE","e"} : Key{"|x|","absolute"}) : Key{"Rand","rand()"},
        hasLayerKey ? Key{"Rand","rand()"} : Key{"|x|","absolute"}, {"±","negate"}};
  } else {
    keys = {{"A","A"},{"B","B"},{"C","C"},{"AND"," AND "},
        {"D","D"},{"E","E"},{"F","F"},{"OR"," OR "},
        {"≪"," << "},{"≫"," >> "},{"NOT","NOT "},{"XOR"," XOR "},
        {"0x","0x"},{"0b","0b"},{"0o","0o"},{"mod"," MOD "}};
    if (hasLayerKey) {
      keys.insert(keys.end(), {m_layout == 1 ? Key{"123 ›","layer",Face::Layer} : Key{"f(x) ›","layer",Face::Layer},
          {"( )","paren",Face::Edit},{"⌫","backspace",Face::Edit},{"=","evaluate",Face::Equals}});
    } else {
      keys.insert(keys.end(), {{"ROL"," ROL "},{"ROR"," ROR "},{"NAND"," NAND "},{"NOR"," NOR "}});
    }
  }

  auto pad = row(Tokens::spaceP8 * scale);
  pad->setAlign(FlexAlign::Start);
  pad->setFlexGrow(1.0F);
  pad->setMinWidth(0.0F);
  for (std::size_t index = 0; index < 4; ++index) {
    auto keysInColumn = column(Tokens::spaceP8 * scale);
    keysInColumn->setFlexGrow(1.0F);
    keysInColumn->setMinWidth(0.0F);
    if (layer == Layer::Basic && index == 3) {
      keysInColumn->setFill(colorSpecFromRole(ColorRole::Accent, Tokens::componentPhoneChipTint));
      keysInColumn->setRadius(Style::scaledRadius(Tokens::radiusR16, scale));
    }
    for (std::size_t j = index; j < keys.size(); j += 4) {
      const auto key = keys[j];
      auto control = button(std::string(key.icon), key.value == "backspace" ? tr("backspace") : std::string(key.icon),
          key.face, scale, [this, value = std::string(key.value), layer] {
            if (value == "clear" || value == "backspace" || value == "evaluate" || value == "layer" || value == "units") {
              commands().run("calculator." + value);
            } else if (value == "paren") {
              parentheses();
            } else if (value == "negate") {
              negate();
            } else if (value == "second") {
              m_second = (m_second + 1) % 3;
              rebuildView();
            } else if (value == "reciprocal" || value == "absolute") {
              if (m_input && !m_input->value().empty()) {
                m_input->setValue((value == "absolute" ? "abs(" : "1/(") + m_input->value() + ")");
                inputChanged();
              } else {
                insert(value == "absolute" ? "abs(" : "1/(");
              }
            } else if (value == "memory-recall") {
              if (!m_memory.empty()) {
                insert(localizeResult(m_memory));
              }
            } else if (value == "memory-clear") {
              m_memory.clear();
            } else if (value == "memory-add") {
              if (m_input && !m_input->value().empty()) {
                m_addMemory = true;
                submit(true);
              }
            } else {
              if (layer == Layer::Integer && (value.size() == 1 && std::string_view("ABCDEF").contains(value[0]))) {
                insertHexDigit(value[0]);
              } else {
                insert(value);
              }
            }
          });
      control->setMinWidth(0.0F);
      if (key.face == Face::Layer) {
        control->setDirection(FlexDirection::Vertical);
        control->setGap(Tokens::spaceP2 * scale);
        auto dots = row(Tokens::spaceP4 * scale);
        for (auto indexLayer : {Layer::Basic, Layer::Scientific, Layer::Integer}) {
          if (m_layout == 2 && indexLayer == Layer::Basic) {
            continue;
          }
          auto dot = std::make_unique<Flex>();
          dot->setMinWidth(Tokens::spaceP4 * scale);
          dot->setMinHeight(Tokens::spaceP4 * scale);
          dot->setRadius(Tokens::spaceP2 * scale);
          dot->setFill(colorSpecFromRole(indexLayer == layer ? ColorRole::AccentText : ColorRole::Label3));
          dots->addChild(std::move(dot));
        }
        control->addChild(std::move(dots));
      }
      keysInColumn->addChild(std::move(control));
    }
    pad->addChild(std::move(keysInColumn));
  }
  parent.addChild(std::move(pad));
}

std::unique_ptr<Node> CalculatorApp::buildHistory(float scale, bool sheet) {
  auto panel = column(Tokens::spaceP8 * scale);
  const float width = kHistoryWidth * scale;
  panel->setMinWidth(width);
  panel->setMaxWidth(width);
  panel->setPadding(Tokens::spaceP8 * scale);
  panel->setCardStyle(scale);
  if (sheet) {
    panel->setMinHeight(Tokens::sizeControlL * scale * 7.0F);
  }

  auto header = row(Tokens::spaceP4 * scale);
  auto title = label(tr("history"), Style::fontSizeTitle * scale, ColorRole::Label1);
  title->setFlexGrow(1.0F);
  header->addChild(std::move(title));
  auto clear = button("⌫", tr("clearhistory"), Face::Function, scale, [this] {
    m_history.clear();
  });
  clear->setControlHeight(Tokens::sizeControlS * scale);
  header->addChild(std::move(clear));
  panel->addChild(std::move(header));

  auto search = std::make_unique<Input>();
  m_search = search.get();
  if (sheet) {
    DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] {
      if (m_sheet == Sheet::History && m_search && !m_window->input().focusedArea()) {
        m_window->input().setFocus(m_search->inputArea());
      }
    });
  }
  search->setValue(m_historyFilter);
  search->inputArea()->setTabFocusKey("calculator.search");
  search->setOnKeyEvent([this](std::uint32_t sym, std::uint32_t mods) {
    if (sym == XKB_KEY_h && mods == KeyMod::Ctrl) {
      if (m_sheet == Sheet::History) {
        setSheet(Sheet::None);
      } else {
        focusExpression();
      }
      return true;
    }
    return false;
  });
  search->setPlaceholder(tr("search"));
  search->setControlHeight(Tokens::sizeControlM * scale);
  search->setMinLayoutWidth(0.0F);
  search->setOnChange([this](const std::string& value) {
    m_historyFilter = value;
    filterHistory();
  });
  panel->addChild(std::move(search));

  auto list = std::make_unique<VirtualListView>();
  list->setAdapter(this);
  list->setContentScale(scale);
  list->setFlexGrow(1.0F);
  list->setMinHeight(Tokens::sizeControlL * scale);
  m_list = list.get();
  panel->addChild(std::move(list));
  return panel;
}

float CalculatorApp::measureItem(Renderer&, std::size_t index, float) {
  return (Tokens::sizeControlL + (m_sections[index] ? Tokens::sizeControlS : 0.0F)) * m_scale;
}

std::unique_ptr<Node> CalculatorApp::createItem() { return std::make_unique<HistoryRow>(); }

void CalculatorApp::bindItem(Renderer&, Node& node, std::size_t index, float, bool) {
  auto& item = static_cast<HistoryRow&>(node);
  auto entry = m_visibleHistory[index];
  constexpr std::array sections{"", "pinned", "today", "yesterday", "earlier"};
  const auto section = m_sections[index];
  item.heading->setVisible(section != 0);
  item.heading->setText(section ? tr(sections[section]) : std::string{});
  item.heading->setFontSize(Style::fontSizeCaption * m_scale);
  item.heading->setLineHeight(Tokens::sizeControlS * m_scale);
  item.main->setFontSize(Tokens::typeBody.size * m_scale);
  item.extra->setFontSize(Tokens::typeTitle3.size * m_scale);
  const std::string display = (entry->pinned ? "★ " : "") + concise(entry->settings.expression, 36) + " = "
      + concise(entry->value, 32);
  item.main->setText(display);
  item.main->setTooltip(shortDate(entry->timestamp));
  item.main->setControlHeight(Tokens::sizeControlL * m_scale);
  item.main->setOnClick([this, entry] {
    useHistory(*entry, (loop().display().keyboardModifiers() & KeyMod::Alt) != 0);
  });
  item.extra->setControlHeight(Tokens::sizeControlL * m_scale);
  item.extra->setOnClick([this, entry, extra = item.extra] {
    float x = 0;
    float y = 0;
    Node::absolutePosition(extra, x, y);
    m_window->openContextMenu({
        {.id = 1, .label = tr("usevalue")},
        {.id = 2, .label = tr("useexpression")},
        {.id = 3, .label = tr("copy")},
        {.id = 4, .label = tr(entry->pinned ? "unpin" : "pin")},
    }, x, y, [this, entry](std::int32_t id) {
      if (id == 1 || id == 2) {
        useHistory(*entry, id == 2);
      } else if (id == 3) {
        if (auto* clipboard = Input::textClipboard()) {
          clipboard->setClipboardText(localizeResult(entry->value));
        }
      } else if (id == 4) {
        m_history.setPinned(entry->id, !entry->pinned);
      }
    });
  });
}

std::unique_ptr<Node> CalculatorApp::buildPicker(float scale, Sheet sheet) {
  auto panel = column(Tokens::spaceP8 * scale);
  panel->setPadding(Tokens::spaceP12 * scale);
  panel->setMinWidth((sheet == Sheet::Bits ? 240.0F : 260.0F) * scale);
  panel->setCardStyle(scale);
  if (sheet == Sheet::Bits) {
    auto operations = row(Tokens::spaceP4 * scale);
    for (const std::string op : {"ROL", "ROR", "NAND", "NOR"}) {
      operations->addChild(button(op, op, Face::Function, scale, [this, op] {
        setSheet(Sheet::None);
        insert(" " + op + " ");
      }));
    }
    panel->addChild(std::move(operations));
    if (m_result.bases.size() != 4) {
      return panel;
    }
    std::uint64_t bits = 0;
    const auto& hex = m_result.bases[1];
    const auto parsed = std::from_chars(hex.data(), hex.data() + hex.size(), bits, 16);
    if (parsed.ec != std::errc{}) {
      return panel;
    }
    panel->addChild(label(tr("binary"), Style::fontSizeTitle * scale, ColorRole::Label1));
    auto list = std::make_unique<ScrollView>();
    list->setContentScale(scale);
    list->setMinHeight(Tokens::sizeControlL * scale * static_cast<float>(std::min<unsigned>(m_request.wordSize / 8, 4)));
    list->setMaxHeight(Tokens::sizeControlL * scale * 4);
    for (int i = m_request.wordSize - 1; i >= 0;) {
      auto keys = row(Tokens::spaceP4 * scale);
      for (int j = 0; j < 8 && i >= 0; ++j, --i) {
        const auto mask = std::uint64_t{1} << static_cast<unsigned>(i);
        auto bit = button((bits & mask) != 0 ? "1" : "0", i18n::tr("calculator.togglebit", "bit", i), Face::Digit, scale,
            [this, value = bits ^ mask] {
              char buffer[65]{};
              const auto chars = std::to_chars(buffer, buffer + sizeof(buffer), value, 2);
              setSheet(Sheet::None);
              m_input->setValue("0b" + std::string(buffer, chars.ptr));
              inputChanged();
            });
        bit->setFlexGrow(1.0F);
        bit->setMinWidth(Tokens::sizeControlS * scale);
        keys->addChild(std::move(bit));
      }
      list->content()->addChild(std::move(keys));
    }
    panel->addChild(std::move(list));
  } else if (sheet == Sheet::Units) {
    panel->addChild(label(tr("unitpicker"), Style::fontSizeTitle * scale, ColorRole::Label1));
    auto list = std::make_unique<ScrollView>();
    list->setContentScale(scale);
    list->setMinHeight(Tokens::sizeControlL * scale * 5);
    list->setMaxHeight(Tokens::sizeControlL * scale * 5);
    for (const auto& [title, choices] : categories) {
      list->content()->addChild(label(tr(title), Style::fontSizeCaption * scale));
      auto buttons = row(Tokens::spaceP4 * scale);
      std::string_view units(choices);
      while (!units.empty()) {
        const auto space = units.find(' ');
        const auto unit = std::string(units.substr(0, space));
        auto chip = button(unit, i18n::tr("calculator.convert", "unit", unit), Face::Edit, scale, [this, unit] {
          setSheet(Sheet::None);
          useUnit(unit);
        });
        chip->setFlexGrow(1.0F);
        chip->setMinWidth(0.0F);
        buttons->addChild(std::move(chip));
        units.remove_prefix(space == std::string_view::npos ? units.size() : space + 1);
      }
      list->content()->addChild(std::move(buttons));
    }
    panel->addChild(std::move(list));
  }
  return panel;
}

void CalculatorApp::maybeRefreshRates() {
  const auto now = std::chrono::steady_clock::now();
  const bool older = m_result.rateDate > 0 && std::time(nullptr) - m_result.rateDate >= 86400;
  if (!m_proxy || !m_calculatorPresent || m_rateCall.isPending()
      || (m_result.status != Status::NoRates && !older) || now - m_lastRefresh < std::chrono::minutes(5)) {
    return;
  }
  m_lastRefresh = now;
  const auto at = m_generation;
  try {
    m_rateCall = m_proxy->callMethodAsync(wire::kRefresh).onInterface(wire::kService)
        .withTimeout(std::chrono::seconds(45)).uponReplyInvoke(
            [this, at](std::optional<sdbus::Error> error, std::uint8_t result) {
              if (!error && static_cast<RateStatus>(result) == RateStatus::Updated && at == m_generation
                  && !m_committed && m_showing) {
                submit(false);
              }
            });
  } catch (const sdbus::Error&) {
  }
}
