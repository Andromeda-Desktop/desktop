#include "config/config_service.h"
#include "i18n/i18n.h"
#include "render/render_context.h"
#include "shell/auth/clock_style.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/glass_clock_widget.h"
#include "shell/editor/text_tools.h"
#include "shell/lockscreen/lock_editor.h"
#include "tokens/desktop_clock.h"
#include "widgets/desktop_widget_layout.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <tuple>
#include <utility>

// The user's own texts on the lock screen's side of the editor: placed widgets that the clock's glass draws.

namespace {
  // How near to the middle of the screen a text holds to it.
  constexpr float kSnap = 8.0F;
  // Words are read best in the sky of a picture.
  constexpr float kSky = 0.28F;
  constexpr double kNewSize = 84.0;
  // In the place of the clock.
  constexpr double kLargeSize = 150.0;
  // The most of the screen's width that a text takes: a longer one gets smaller.
  constexpr float kWidest = 0.92F;
  // The clock beside a text that it left no room for: small, at the top, its middle in thousandths of the screen.
  constexpr int kSmallClock = 56;
  constexpr ClockAt kSmallAt{.x = 500, .y = 130};
} // namespace

int LockEditor::textAt() const {
  const auto& placed = m_draft.placed;
  const auto isText = [](const LockEditorFree::Item& item) { return item.type == desktop_clock::kWordsType; };
  const int picked = m_freeState.selected;
  if (picked >= 0 && picked < static_cast<int>(placed.size()) && isText(placed[static_cast<std::size_t>(picked)])) {
    return picked;
  }
  const auto first = std::ranges::find_if(placed, isText);
  return first != placed.end() ? static_cast<int>(first - placed.begin()) : -1;
}

editor::WidgetSettings LockEditor::textSettings() const {
  const int at = textAt();
  return at >= 0 ? m_draft.placed[static_cast<std::size_t>(at)].settings : editor::newText();
}

editor::ClockTools LockEditor::textTools() const {
  const desktop_clock::Settings text = desktop_clock::settingsFrom(desktop_clock::kWordsType, textSettings());
  const int at = textAt();
  std::string note;
  if (at >= 0 && text.behind && !m_free.dragging()) {
    note = depthNoteOf(
        text.material == desktop_clock::Material::Glass, true,
        m_free.answerOf(m_draft.placed[static_cast<std::size_t>(at)].id)
    );
  }
  return editor::textTools(text, m_shelf->colours(), std::move(note));
}

void LockEditor::fitText(LockEditorFree::Item& item) {
  if (m_surface == nullptr || !m_surface->renderTarget().isReady()) {
    return;
  }
  m_renderContext->makeCurrent(m_surface->renderTarget());
  const auto boxOf = [&](const desktop_clock::Settings& text) {
    return clockBox(
        m_surface->renderTarget().renderer(), text, m_draft.hour24, desktop_widgets::widgetContentScale(m_scale)
    );
  };
  const desktop_clock::Settings text = desktop_clock::settingsFrom(item.type, item.settings);
  auto [w, h] = boxOf(text);
  if (const float widest = kWidest * m_width; w > widest) {
    editor::setSlider(
        item.settings, editor::ClockSlider::Size,
        std::max(static_cast<float>(Tokens::componentDesktopClockWordsMin), std::floor(text.size * widest / w))
    );
    std::tie(w, h) = boxOf(desktop_clock::settingsFrom(item.type, item.settings));
  }
  AuthRect& box = item.box;
  box.x = std::round(box.x + (box.w - w) * 0.5F);
  box.y = std::round(box.y + (box.h - h) * 0.5F);
  box.w = std::ceil(w);
  box.h = std::ceil(h);
  // On the screen, and over the password.
  box.x = std::clamp(box.x, 0.0F, std::max(0.0F, m_width - box.w));
  box.y = std::clamp(box.y, 0.0F, std::max(0.0F, m_height - box.h));
  if (lock_free::overlaps(box, m_zones.auth) && m_zones.auth.y >= box.h) {
    box.y = m_zones.auth.y - box.h;
  }
}

void LockEditor::dressText(const std::function<void(editor::WidgetSettings&)>& dress, std::string_view run) {
  if (textAt() < 0 && !makeText()) {
    return;
  }
  const auto at = static_cast<std::size_t>(textAt());
  editor::WidgetSettings next = m_draft.placed[at].settings;
  dress(next);
  if (next == m_draft.placed[at].settings) {
    // An over-limit paste can leave the stored value unchanged; sync the field without a new undo step.
    if (run == "words") {
      refresh();
    }
    return;
  }
  // Writing a text that was just made is one step with making it.
  if (run != "words" || m_freshText != m_draft.placed[at].id) {
    change(run);
    m_freshText.clear();
  }
  LockEditorFree::Item& item = m_draft.placed[at];
  item.settings = std::move(next);
  fitText(item);
  m_freeState.selected = static_cast<int>(at);
  refresh();
}

bool LockEditor::makeText() {
  if (m_draft.lock.theme == "ryoku" || m_width <= 0.0F) {
    return false;
  }
  change();
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  LockEditorFree::Item item{
      .id = std::format("lockscreen-widget-{:016x}", static_cast<std::uint64_t>(stamp)),
      .type = std::string(desktop_clock::kWordsType),
      .box = {m_width * 0.5F, m_height * kSky, 0.0F, 0.0F},
      .settings = editor::newText(),
  };
  item.settings.insert_or_assign("text", i18n::tr("editor.text.sample"));
  item.settings.insert_or_assign("size", kNewSize);
  fitText(item);
  const auto overClock = [&] { return lock_free::overlaps(item.box, m_frameRect); };
  // The words take the clock's place, and the time stands small over them.
  const auto takePlace = [&] {
    m_draft.lock.clockSize = std::to_string(kSmallClock);
    m_draft.lock.clockPlace = clockPlaceText(kSmallAt);
    item.settings.insert_or_assign("size", kLargeSize);
    fitText(item);
  };
  const bool inPicture = layout() == AuthLayout::Picture;
  if (inPicture && textAt() < 0 && overClock()) {
    takePlace();
  } else {
    clearText(item);
    if (overClock() && inPicture) {
      takePlace();
    } else if (overClock()) {
      // Glass on the glass of the clock could not be read.
      item.settings.insert_or_assign("material", std::string("solid"));
    }
  }
  m_freshText = item.id;
  m_draft.placed.push_back(std::move(item));
  m_draft.lock.placed = true;
  m_freeState.selected = static_cast<int>(m_draft.placed.size()) - 1;
  return true;
}

void LockEditor::clearText(LockEditorFree::Item& item) const {
  // Clear of the clock and of the other texts, and not under the editor's own bar: below them, else above, else where
  // it is.
  const float top = m_chrome->top().bottom();
  std::vector<AuthRect> taken{m_frameRect};
  for (const LockEditorFree::Item& other : m_draft.placed) {
    taken.push_back(other.box);
  }
  const auto free = [&](const AuthRect& box) {
    return box.y >= top && !lock_free::overlaps(box, m_zones.auth) && box.bottom() <= m_height
        && std::ranges::none_of(taken, [&](const AuthRect& each) { return lock_free::overlaps(each, box); });
  };
  const AuthRect wanted = item.box;
  const float gap = Tokens::spaceP16 * m_scale;
  for (const float step : {gap, -gap}) {
    AuthRect box = wanted;
    while (!free(box) && box.y >= top && box.bottom() <= m_height) {
      box.y += step;
    }
    if (free(box)) {
      item.box = box;
      return;
    }
  }
}

void LockEditor::setWords(const std::string& words) {
  const std::string kept = desktop_clock::wordText(words);
  // What is typed first makes the text.
  if (textAt() < 0 && kept.empty()) {
    if (!words.empty()) {
      refresh();
    }
    return;
  }
  dressText([&](editor::WidgetSettings& settings) { settings.insert_or_assign("text", kept); }, "words");
}

void LockEditor::addText() {
  if (makeText()) {
    m_chrome->typeWords();
    refresh();
  }
}

void LockEditor::moveText(LockEditorFree::Item& item, float x, float y) {
  AuthRect box = m_free.drag(x, y, m_scale);
  const float middle = m_width * 0.5F;
  m_textSnapped = std::abs(box.x + box.w * 0.5F - middle) < kSnap * m_scale;
  if (m_textSnapped) {
    box.x = middle - box.w * 0.5F;
  }
  box.x = std::round(std::clamp(box.x, 0.0F, std::max(0.0F, m_width - box.w)));
  box.y = std::round(std::clamp(box.y, 0.0F, std::max(0.0F, m_height - box.h)));
  change("place");
  item.box = box;
}

void LockEditor::stretchText(LockEditorFree::Item& item, float x, float y) {
  const AuthRect& from = m_free.dragStart();
  const float cx = from.x + from.w * 0.5F;
  const float cy = from.y + from.h * 0.5F;
  const float start = std::hypot(from.w * 0.5F, from.h * 0.5F);
  if (start < 1.0F) {
    return;
  }
  const float size = std::clamp(
      m_textBase * std::hypot(x - cx, y - cy) / start, static_cast<float>(Tokens::componentDesktopClockWordsMin),
      static_cast<float>(Tokens::componentDesktopClockSizeMax)
  );
  change("place");
  item.settings.insert_or_assign("size", static_cast<double>(std::round(size)));
  fitText(item);
}
