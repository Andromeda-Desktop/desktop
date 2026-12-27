// The photo editor's Remove (rulebook 9.19): what was pressed or brushed goes, and the rest of the photo fills its place.
#include "ui/files/photo_editor.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

using photo_edit::Mask;
using photo_edit::Picture;

namespace {
  constexpr Logger kLog("photo-editor");
} // namespace

void PhotoEditor::buildRemove() {
  auto& cells = m_cells[static_cast<std::size_t>(Group::Remove)];
  auto words = std::make_unique<Flex>();
  words->setDirection(FlexDirection::Vertical);
  words->setJustify(FlexJustify::Center);
  words->setAlign(FlexAlign::Start);
  words->setGap(Tokens::spaceP2 * m_scale);
  words->addChild(ui::label({.out = &m_removeHow, .fontSize = Style::fontSizeBody * m_scale, .fontWeight = FontWeight::SemiBold,
                             .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::End}));
  words->addChild(ui::label({.text = i18n::tr("desk.photo.take-out.note"), .fontSize = Style::fontSizeCaption * m_scale, .fontWeight = FontWeight::Medium,
                             .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 2}));
  m_removeWords = static_cast<Flex*>(addChild(std::move(words)));
  cells.push_back(m_removeWords);

  m_eraser = static_cast<PhotoDial*>(addChild(std::make_unique<PhotoDial>(
      m_scale, PhotoDial::Look{.id = "eraser", .name = {}, .step = 1.0F, .shown = 1.0F, .wedge = true})));
  m_eraser->setWedge(i18n::tr("desk.photo.take-out.brush"), kEraserLeast, kEraserMost, kEraser, false);
  m_eraser->onBegin = [] {};
  m_eraser->onEnd = [] {};
  m_eraser->onChange = [this](float v) {
    m_session->eraser = std::round(v);
    m_eraser->show(m_session->eraser);
    refresh();
  };
  m_eraser->onStep = [this](const void*, float v) { m_eraser->onChange(v); };
  m_eraser->show(m_session->eraser);
  cells.push_back(m_eraser);

  m_tryAgain = addTile({.id = "try-again", .name = i18n::tr("desk.photo.take-out.again"), .tip = i18n::tr("desk.photo.take-out.again-tip"), .glyph = "refresh"},
                       [this] { tryAgain(); });
  cells.push_back(m_tryAgain);
  m_bringBack = addTile({.id = "bring-back", .name = i18n::tr("desk.photo.take-out.back"), .tip = i18n::tr("desk.photo.take-out.back-tip"), .glyph = "arrow-back-up"},
                        [this] { bringBack(); });
  cells.push_back(m_bringBack);
}

void PhotoEditor::syncRemove() {
  using State = photo_parts::Finder::State;
  const auto state = m_session->finder != nullptr ? m_session->finder->state() : State::None;
  m_removeHow->setText(i18n::tr(state == State::Ready || state == State::Starting ? "desk.photo.take-out.press" : "desk.photo.take-out.brush-over"));
  const bool on = live() && patchNow() >= 0;
  m_eraser->setEnabled(live());
  m_tryAgain->setEnabled(on && m_going.empty());
  m_bringBack->setEnabled(on);
}

const Picture& PhotoEditor::picture() { return m_session->mended != nullptr ? *m_session->mended : m_session->preview; }
const Picture& PhotoEditor::beyond() { return m_session->mendedBeyond != nullptr ? *m_session->mendedBeyond : m_session->beyond; }

// The preview and everything read from it follow what was taken out.
void PhotoEditor::patchesChanged() {
  Session& at = *m_session;
  const auto& now = at.now.recipe.patches;
  if (!at.ready || at.mendedWith == now) {
    return;
  }
  at.mendedWith = now;
  at.mended = now.empty() || at.pixels == nullptr ? nullptr : std::make_shared<const Picture>(photo_edit::mended(at.preview, at.pixels, at.size, now));
  at.mendedBeyond = now.empty() || at.pixelsBeyond == nullptr
      ? nullptr
      : std::make_shared<const Picture>(photo_edit::mended(at.beyond, at.pixelsBeyond, at.size, now, true));
  at.edges = nullptr;
  at.patch = at.patch < static_cast<int>(now.size()) ? at.patch : -1;
  m_known.clear();
  m_coversFor.clear();
  m_autoLight.reset();
  m_thing = nullptr;
  m_markedDirty = true;
}

int PhotoEditor::patchAt(photo_edit::Point at) const {
  const auto& patches = m_session->now.recipe.patches;
  const int x = static_cast<int>(at.x * static_cast<float>(m_session->size.width));
  const int y = static_cast<int>(at.y * static_cast<float>(m_session->size.height));
  for (std::size_t i = patches.size(); i-- > 0;) {
    const auto& p = *patches[i];
    if (x >= p.x && y >= p.y && x < p.x + p.picture.width && y < p.y + p.picture.height &&
        p.picture.rgba[(((static_cast<std::size_t>(y - p.y) * static_cast<std::size_t>(p.picture.width)) + static_cast<std::size_t>(x - p.x)) * 4) + 3] != 0) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

int PhotoEditor::patchNow() const {
  const int count = static_cast<int>(m_session->now.recipe.patches.size());
  return m_session->patch >= 0 && m_session->patch < count ? m_session->patch : count - 1;
}

bool PhotoEditor::goneAlready(const Mask& mask) const {
  const auto& patches = m_session->now.recipe.patches;
  if (patches.empty()) {
    return false;
  }
  std::vector<std::uint8_t> gone(mask.cover.size());
  for (const PatchPtr& patch : patches) {
    const Mask one = photo_fill::maskOf(*patch, m_session->size);
    for (std::size_t i = 0; i < std::min(gone.size(), one.cover.size()); ++i) {
      gone[i] = std::max(gone[i], one.cover[i]);
    }
  }
  std::size_t all = 0;
  std::size_t in = 0;
  for (std::size_t i = 0; i < gone.size(); ++i) {
    if (mask.cover[i] > 127) {
      ++all;
      in += gone[i] > 127 ? 1 : 0;
    }
  }
  return in * 2 > all;
}

std::optional<Mask> PhotoEditor::goingMask() const {
  std::optional<Mask> out;
  const auto add = [&out](const Mask& mask) { out = out ? photo_parts::together(*out, mask) : mask; };
  for (const Going& going : m_going) {
    add(*going.mask);
  }
  // The place that was pressed shows, so that it is clear what comes back.
  if (!out && m_session->patch >= 0 && patchNow() == m_session->patch) {
    add(photo_fill::maskOf(*m_session->now.recipe.patches[static_cast<std::size_t>(m_session->patch)], m_session->size));
  }
  return out;
}

void PhotoEditor::takeOut(Mask what) {
  if (!live() || photo_parts::empty(what) || m_session->now.recipe.patches.size() + m_going.size() >= photo_edit::kMostPatches) {
    syncParts();
    return;
  }
  m_session->patch = -1;
  m_going.push_back({.id = ++m_goingId, .mask = std::make_shared<const Mask>(std::move(what)), .again = nullptr});
  syncControls();
  fillNext();
}

void PhotoEditor::tryAgain() {
  const int at = patchNow();
  if (!live() || at < 0 || !m_going.empty()) {
    return;
  }
  const PatchPtr& patch = m_session->now.recipe.patches[static_cast<std::size_t>(at)];
  m_going.push_back({.id = ++m_goingId, .mask = std::make_shared<const Mask>(photo_fill::maskOf(*patch, m_session->size)), .again = patch});
  syncControls();
  fillNext();
}

void PhotoEditor::bringBack() {
  const int at = patchNow();
  if (!live() || at < 0) {
    return;
  }
  once([at](Step step) {
    step.recipe.patches.erase(step.recipe.patches.begin() + at);
    return step;
  });
  m_session->patch = -1;
  m_markedDirty = true;
  syncControls();
}

void PhotoEditor::fillNext() {
  if (m_filling || m_going.empty()) {
    if (m_going.empty() && m_askLater) {
      ask(*std::exchange(m_askLater, std::nullopt));
    }
    return;
  }
  m_filling = true;
  const Going& going = m_going.front();
  std::vector<PatchPtr> with = m_session->now.recipe.patches;
  std::erase(with, going.again);
  BlockingPool::instance().run<PatchPtr>(
      m_alive,
      [source = m_session->source, pixels = m_session->pixels, size = m_session->size, with = std::move(with), mask = going.mask, again = going.again] {
        const auto hole = again != nullptr ? photo_fill::holeOf(*again) : photo_fill::withLooseEnds(photo_fill::holeOf(*mask, size), pixels, size, with);
        return photo_fill::fill(pixels, size, with, hole, again != nullptr ? again->attempt + 1 : 0);
      },
      [this, id = going.id, again = going.again](const PatchPtr& patch) {
        m_filling = false;
        if (!m_going.empty() && m_going.front().id == id) { // else it was called back meanwhile
          m_going.erase(m_going.begin());
          m_unfilled = patch == nullptr;
          if (patch != nullptr && live()) {
            m_changing ? static_cast<void>(m_filled.emplace_back(patch, again)) : setFilled(patch, again);
          }
          syncControls();
        }
        fillNext();
      });
}

void PhotoEditor::setFilled(const PatchPtr& patch, const PatchPtr& instead) {
  once([&](Step step) {
    auto& patches = step.recipe.patches;
    if (instead == nullptr) {
      patches.push_back(patch);
    } else if (const auto it = std::ranges::find(patches, instead); it != patches.end()) {
      *it = patch;
    }
    return step;
  });
  kLog.debug("photo edit removed {} in all, {}x{} attempt {}", m_session->now.recipe.patches.size(), patch->picture.width, patch->picture.height,
             patch->attempt); // tests/e2e/files_photo_remove.sh
}
