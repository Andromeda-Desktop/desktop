#include "player_app.h"

#include "app/file_chooser.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/log.h"
#include "cut_panel.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "stage.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/context_menu.h"
#include "ui/palette.h"
#include "ui/style.h"
#if !defined(__APPLE__)
#include "video_surface.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <glib.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("player");
  constexpr double kPicture = 1.0 / 30.0; // about one: the last picture that is kept is this much before an end

  // For mpv: the pieces one after another, or the file itself while it is whole.
  std::string preview(const CutList& list) {
    if (list.whole()) {
      return list.pieces().front().file.string();
    }
    // mpv leaves a picture out that is before the beginning, and the numbers here are rounded.
    constexpr double kRound = 0.0005;
    std::string out = "edl://";
    for (const video_cut::Part& part : list.parts()) {
      const std::string file = part.file.string();
      const double from = std::max(0.0, part.from - kRound);
      out += std::format("%{}%{},{:.6f},{:.6f};", file.size(), file, from, part.to - part.from);
    }
    return out;
  }

  // "Holiday (cut).mp4" beside the video, or what else was done to it; in Videos when its folder can't be written.
  fs::path copyFor(const CutList& list) {
    const CutPiece& piece = list.pieces().front();
    const fs::path& first = piece.file;
    const std::string kind = !list.whole() ? "player.cut.copy-name" : piece.view.whole() ? "player.cut.turned-name" : "player.cut.cropped-name";
    std::error_code ec;
    fs::path folder = first.parent_path();
    if (::access(folder.c_str(), W_OK) != 0) {
      const char* videos = g_get_user_special_dir(G_USER_DIRECTORY_VIDEOS);
      folder = videos != nullptr ? fs::path(videos) : fs::path(g_get_home_dir());
      fs::create_directories(folder, ec);
    }
    const std::string extension = video_cut::extensionFor(first);
    const std::string name = first.stem().string();
    fs::path out = folder / (i18n::tr(kind, "name", name) + extension);
    for (int number = 2; fs::exists(out, ec); ++number) {
      out = folder / (i18n::tr(kind + "-number", "name", name, "number", number) + extension);
    }
    return out;
  }
} // namespace

bool PlayerWindow::canCut() const {
#if defined(__APPLE__)
  return false; // two videos in one window were never tried there
#else
  const MpvPlayer::State& st = mpv().state();
  return ready() && !m_cutOpening && m_window != nullptr && m_pip == nullptr && !st.idle && st.hasVideo && st.path.starts_with('/');
#endif
}

void PlayerWindow::startCut() {
  if (!canCut()) {
    return;
  }
  mpv().setPaused(true);
  m_cutOpening = true;
  BlockingPool::instance().run<video_cut::Facts>(
      mpv().state().path, m_alive, [path = mpv().state().path] { return video_cut::look(path); },
      [this, path = mpv().state().path](const video_cut::Facts& facts) {
        m_cutOpening = false;
        if (!canCut() || mpv().state().path != path) {
          return;
        }
        if (facts.length < CutList::kShortest) {
          toast(i18n::tr("player.cut.not-this"));
          return;
        }
        openCut(CutList(path, facts));
      });
}

void PlayerWindow::openCut(CutList pieces) {
  if (m_window == nullptr) {
    return;
  }
  const MpvPlayer::State& st = mpv().state();
  m_cut = std::make_unique<CutSession>(std::move(pieces), [this] {
    if (m_cut->panel != nullptr) {
      m_cut->panel->refresh();
      m_window->invalidate();
    }
  });
  m_window->closePopover();
  m_cut->preview.attach(m_app.loop().pollLoop(), [this](bool) { syncCut(); });
  MpvPlayer& engine = m_cut->preview.engine();
  if (!engine.initialize() || !placeVideo(m_cut->preview)) {
    m_cut.reset();
    toast(i18n::tr("player.cut.not-this"));
    return;
  }
#if !defined(__APPLE__)
  m_cut->preview.video()->setOverAnother(); // the newer one stands over the other
#endif
  kLog.info("cutting {}", m_cut->list.pieces().front().file.string());
  engine.setVolume(st.volume);
  if (st.muted) {
    engine.toggleMute();
  }
  const bool whole = m_cut->list.whole();
  m_cut->at = whole ? std::clamp(st.position, 0.0, std::max(0.0, m_cut->list.length() - kPicture)) : 0.0;
  playCut(MpvPlayer::LoadMode::ReplaceAndHold);
  resetControls();
  m_window->requestRebuild();
  m_window->refreshNavigation();
}

void PlayerWindow::leaveCut() {
  if (m_cut == nullptr) {
    return;
  }
  if (m_cut->saving.has_value()) {
    *m_cut->saving->stop = true; // its end is told by the worker
    return;
  }
  // The button or the key that asked for this belongs to what goes away.
  DeferredCall::callLaterIfAlive(m_cut->alive, [this] { dropCut(true); });
}

void PlayerWindow::dropCut(bool keep) {
  if (m_cut == nullptr) {
    return;
  }
  const CutList list = m_cut->list;
  m_cut->stopSaving();
  m_cut.reset();
  updateInhibit();
  if (m_window == nullptr) {
    return;
  }
  kLog.debug("cutting ended");
  resetControls();
  m_window->requestRebuild();
  m_window->refreshNavigation();
  showControls();
  if (keep && list.changed()) {
    toast(i18n::tr("player.cut.left"), i18n::tr("player.cut.go-on"), [this, list] {
      DeferredCall::callLaterIfAlive(m_alive, [this, list] {
        const MpvPlayer::State& st = mpv().state();
        if (canCut()) {
          openCut(list);
        } else if (m_cut == nullptr && st.idle) {
          play(std::array{list.pieces().front().file.string()});
        }
      });
    });
  }
}

std::unique_ptr<CutPanel> PlayerWindow::buildCutPanel(float scale, float width) {
  auto panel = std::make_unique<CutPanel>(
      scale, m_cut->list, m_cut->pictures,
      CutPanel::Actions{
          .playPause = [this] { toggleCutPlay(); },
          .split = [this] { splitCut(); },
          .remove = [this] { removeCutPiece(); },
          .add = [this] { chooseClips(); },
          .crop = [this] { cropCut(!m_cut->cropping); },
          .turn = [this] { turnCut(false); },
          .shapes = [this](Button& anchor) { cutShapes(anchor); },
          .whole = [this] {
            m_cut->shape = CropShape::free();
            showCutView({.turns = m_cut->shown().view.turns});
          },
          .cancel = [this] { leaveCut(); },
          .save = [this] { saveCut(); },
          .seek = [this](double time) { seekCut(time); },
          .pick = [this](std::size_t index) {
            m_cut->list.pick(index);
            m_cut->panel->refresh();
            showCutState();
          },
          .hold = [this] {
            m_cut->list.hold();
            const MpvPlayer::State& st = m_cut->preview.engine().state();
            m_cut->playing = !st.paused && !st.eof;
          },
          .trim = [this](std::size_t index, CutList::End end, double time) {
            CutSession& cut = *m_cut;
            cut.list.trim(index, end, time);
            const CutPiece& piece = cut.list.pieces()[index];
            // The window shows the picture at the end that moves, from the file itself.
            const std::string file = piece.file.string();
            if (cut.loaded != file || !cut.oneFile) {
              if (cut.loaded != file) {
                cut.loaded = file;
                (void)cut.preview.engine().load(file, end == CutList::End::From ? piece.from : piece.to - kPicture, MpvPlayer::LoadMode::ReplaceAndHold);
              }
              cut.oneFile = true;
              cut.preview.engine().setPaused(true);
            }
            cut.at = end == CutList::End::From ? cut.list.begins(index) : std::max(0.0, cut.list.begins(index + 1) - kPicture);
            cut.wanted = end == CutList::End::From ? piece.from : std::max(piece.from, piece.to - kPicture);
            flushCutSeek();
            showCutPicture();
            cut.panel->setTime(cut.at);
            cut.panel->refresh();
            m_window->invalidate();
          },
          .dropped = [this](std::size_t index, CutList::End end) { dropCutEnd(index, end); },
          .menu = [this](float x, float y) { cutMenu(x, y); },
      }
  );
  panel->setSize(CutPanel::panelWidth(width, scale), CutPanel::panelHeight(scale));
  return panel;
}

std::unique_ptr<Node> PlayerWindow::buildCut(Renderer& renderer, float width, float height) {
  const float s = m_window->uiScale();
  m_immersive = true;
  auto content = std::make_unique<Stage>();
  m_stage = content.get();
  content->setSize(width, height);
  content->setFlexGrow(1.0F);
  auto area = ui::inputArea({});
  area->setSize(width, height);
  letMove(*area, *m_window, s, videoMoves([this] { m_window->toggleFullscreen(); }));
  auto panel = buildCutPanel(s, width);
  m_cut->panel = panel.get();
  m_controlsBar = panel.get();
  m_capsuleFill = panel->fill();
  auto frame = std::make_unique<CropFrame>(s, CropFrame::Host{
      .begin = [this] { m_cut->list.hold(); },
      .change = [this](const video_cut::View& view) {
        m_cut->list.show(m_cut->shown().file, view);
        showCutPicture();
        showCutState();
      },
      .end = [this] {
        m_cut->list.settle();
        noteCutView();
        showCutState();
      }});
  m_cut->frame = frame.get();
  panel->setTime(m_cut->at);
  showCutState();
  content->setPlace([this, area = area.get(), panel = panel.get(), s](float w, float h) {
    area->setSize(w, h);
    placeCutPanel(w, h);
    if (m_videoTop != nullptr) {
      m_videoTop->setSize(w, Tokens::sizeControlM * s);
    }
    if (m_toast.has_value()) {
      m_toast->resize(w, panel->y());
    }
    showCutPicture();
  });
  content->addChild(std::move(area));
  content->addChild(std::move(frame));
  if (m_toast.has_value()) {
    m_toast->attach(*content, renderer, s, width, height);
  }
  if (m_window->contentCards() && !m_window->fullscreen()) {
    content->addChild(buildVideoTop(s));
  }
  content->addChild(std::move(panel));
  return content;
}

void PlayerWindow::cutBesidePlayer() {
  MpvPlayer& engine = m_cut->preview.engine();
  const MpvPlayer::State& own = mpv().state();
  if (!own.paused && !own.idle) {
    mpv().setPaused(true); // a media key, or the panel's card: they mean what is seen
    toggleCutPlay();
  }
  if (std::abs(engine.state().volume - own.volume) > 0.5) {
    engine.setVolume(own.volume);
  }
  if (engine.state().muted != own.muted && !own.idle) {
    engine.toggleMute();
  }
}

void PlayerWindow::syncCut() {
  if (m_cut == nullptr) {
    return;
  }
  takeEarlyKeys();
  if (m_cut == nullptr) {
    return;
  }
  CutSession& cut = *m_cut;
  const MpvPlayer::State& st = cut.preview.engine().state();
  flushCutSeek();
  if (!cut.oneFile && st.path == cut.loaded && st.positionKnown && !cut.wanted && !cut.preview.engine().seekPending()) {
    cut.at = std::clamp(st.position, 0.0, cut.list.length());
    if (cut.panel != nullptr && cut.panel->setTime(cut.at)) {
      m_window->invalidate();
    }
  }
  showCutPicture();
  showCutState();
  updateInhibit();
}

// The window shows one file at a time, and its view is what is cropped and turned. At a join of two that are seen
// differently the preview changes with the first picture behind it.
void PlayerWindow::showCutPicture() {
  CutSession& cut = *m_cut;
  if (cut.panel == nullptr || cut.frame == nullptr || m_stage == nullptr) {
    return;
  }
  const CutPiece& piece = cut.shown();
  const video_cut::Facts& facts = piece.facts;
  MpvPlayer::Framing framing{.turns = piece.view.turns};
  cut.frame->setVisible(cut.cropping);
  if (!cut.cropping) {
    if (!piece.view.whole()) {
      framing.crop = video_cut::storedRect(piece.view, facts.storedWidth, facts.storedHeight, facts.storedTurns);
    }
    cut.preview.engine().setFraming(framing);
    return;
  }
  // All of it, between the title and the panel.
  const float s = m_window->uiScale();
  const float w = m_stage->width();
  const float h = m_stage->height();
  const float side = Tokens::spaceP32 * s;
  const float top = m_videoTop != nullptr ? m_videoTop->y() + m_videoTop->height() + Tokens::spaceP16 * s : side;
  const float bottom = std::max(top + 1.0F, cut.panel->y() - Tokens::spaceP24 * s);
  framing.free = {side / w, top / h, side / w, (h - bottom) / h};
  cut.preview.engine().setFraming(framing);
  const bool turned = piece.view.turns % 2 != 0;
  const auto across = static_cast<float>(turned ? facts.height : facts.width);
  const auto down = static_cast<float>(turned ? facts.width : facts.height);
  const float zoom = std::min((w - 2.0F * side) / across, (bottom - top) / down);
  const float past = CropFrame::reach(s);
  const float x = (w - across * zoom) / 2.0F;
  const float y = (top + bottom - down * zoom) / 2.0F;
  if (std::abs(cut.frame->x() + past - x) > 0.5F || std::abs(cut.frame->y() + past - y) > 0.5F
      || std::abs(cut.frame->width() - 2.0F * past - across * zoom) > 0.5F) {
    kLog.debug("the picture to crop at {:.0f} {:.0f}, {:.0f} x {:.0f}", x, y, across * zoom, down * zoom);
  }
  cut.frame->setPosition(x - past, y - past);
  cut.frame->setSize(across * zoom + 2.0F * past, down * zoom + 2.0F * past);
  if (cut.frame->show(facts.width, facts.height, piece.view, cut.shape)) {
    m_window->invalidate();
  }
}

// In a small window the strip gives its place to the picture while that is cropped.
void PlayerWindow::placeCutPanel(float width, float height) {
  const float s = m_window->uiScale();
  constexpr float kLowest = 420.0F;
  const bool low = m_cut->cropping && height < kLowest * s;
  CutPanel& panel = *m_cut->panel;
  panel.setLow(low);
  panel.setSize(CutPanel::panelWidth(width, s), CutPanel::panelHeight(s, low));
  panel.setPosition(std::round((width - panel.width()) / 2.0F), height - (low ? Tokens::spaceP12 : Tokens::spaceP24) * s - panel.height());
}

void PlayerWindow::noteCutView() const {
  const video_cut::View& view = m_cut->shown().view;
  kLog.debug("the video turned by {} and {:.3f} x {:.3f} of it", view.turns, view.width, view.height);
}

void PlayerWindow::cropCut(bool on) {
  CutSession& cut = *m_cut;
  if (cut.saving.has_value() || cut.cropping == on || cut.panel == nullptr) {
    return;
  }
  cut.cropping = on;
  if (!on && cut.frame->area()->focused()) {
    m_window->input().setFocus(nullptr);
  }
  placeCutPanel(m_stage->width(), m_stage->height());
  showCutPicture();
  showCutState();
  cut.panel->refresh();
  m_window->invalidate();
}

void PlayerWindow::showCutView(const video_cut::View& view) {
  CutSession& cut = *m_cut;
  if (cut.saving.has_value() || cut.panel == nullptr || cut.panel->dragging() || cut.frame->dragging()) {
    return;
  }
  cut.list.hold();
  cut.list.show(cut.shown().file, view);
  cut.list.settle();
  noteCutView();
  showCutPicture();
  showCutState();
  cut.panel->refresh();
  m_window->invalidate();
}

void PlayerWindow::turnCut(bool left) {
  m_cut->shape = m_cut->shape.turned();
  showCutView(CropFrame::turned(m_cut->shown().view, left));
}

// One undo for a key that is held.
void PlayerWindow::nudgeCrop(float dx, float dy, bool size, bool again) {
  if (m_cut->frame->dragging() || m_cut->saving.has_value()) {
    return;
  }
  if (!again) {
    m_cut->list.hold();
  }
  m_cut->frame->nudge(dx, dy, size);
  if (!again) {
    m_cut->list.settle();
  }
  noteCutView();
}

void PlayerWindow::shapeCut(CropShape shape) {
  m_cut->shape = shape;
  const CutPiece& piece = m_cut->shown();
  if (shape != CropShape::free()) {
    showCutView(CropFrame::shaped(piece.facts.width, piece.facts.height, piece.view, shape));
  }
  showCutPicture(); // it keeps the shape from now on
  showCutState();
}

void PlayerWindow::cutShapes(Button& anchor) {
  static constexpr std::array kShapes{CropShape::free(), CropShape::original(), CropShape{1, 1}, CropShape{16, 9}, CropShape{9, 16},
                                      CropShape{4, 3}, CropShape{4, 5}};
  std::vector<ContextMenuControlEntry> entries;
  for (std::size_t i = 0; i < kShapes.size(); ++i) {
    entries.push_back({.id = static_cast<std::int32_t>(i) + 1, .label = kShapes[i].name(), .radio = true, .toggleState = m_cut->shape == kShapes[i] ? 1 : 0});
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::mapToScene(&anchor, 0.0F, anchor.height() + Tokens::spaceP4 * m_window->uiScale(), x, y);
  m_window->openContextMenu(std::move(entries), x, y, [this](std::int32_t id) {
    if (m_cut != nullptr && id > 0 && static_cast<std::size_t>(id) <= kShapes.size()) {
      shapeCut(kShapes[static_cast<std::size_t>(id) - 1]);
    }
  }, AppWindow::ContextMenuOrigin::PopupButton);
}

void PlayerWindow::showCutState() {
  CutSession& cut = *m_cut;
  if (cut.panel == nullptr) {
    return;
  }
  const MpvPlayer::State& st = cut.preview.engine().state();
  CutPanel::State state{.playing = !st.paused && !st.eof && !st.idle,
                        .canSplit = cut.list.canSplit(cut.list.at(cut.at)),
                        .canRemove = cut.list.canRemove(),
                        .canSave = cut.list.changed(),
                        .cropping = cut.cropping,
                        .cropped = !cut.shown().view.whole(),
                        .shape = cut.shape.name()};
  if (cut.saving.has_value()) {
    state.saving = cut.saving->progress;
    state.left = cut.saving->left;
  }
  if (cut.panel->setState(state)) {
    m_window->invalidate();
  }
}

void PlayerWindow::playCut(MpvPlayer::LoadMode mode) {
  CutSession& cut = *m_cut;
  cut.oneFile = false;
  if (std::string next = preview(cut.list); next != cut.loaded) {
    cut.loaded = std::move(next);
    cut.wanted.reset();
    if (!cut.preview.engine().load(cut.loaded, cut.at, mode)) {
      kLog.warn("the pieces can't be shown");
    }
    return;
  }
  cut.wanted = cut.at;
  flushCutSeek();
  if (mode == MpvPlayer::LoadMode::ReplaceAndPlay) {
    cut.preview.engine().setPaused(false);
  }
}

void PlayerWindow::cutChanged() {
  CutSession& cut = *m_cut;
  cut.at = std::clamp(cut.at, 0.0, std::max(0.0, cut.list.length() - kPicture));
  kLog.debug("the new video: {} pieces, {:.3f} s", cut.list.pieces().size(), cut.list.length());
  const MpvPlayer::State& st = cut.preview.engine().state();
  const bool playing = cut.oneFile ? cut.playing : !st.paused && !st.eof;
  playCut(playing ? MpvPlayer::LoadMode::ReplaceAndPlay : MpvPlayer::LoadMode::ReplaceAndHold);
  if (cut.panel != nullptr) {
    cut.panel->setTime(cut.at);
    cut.panel->refresh();
    m_window->invalidate();
  }
  showCutPicture();
  showCutState();
}

void PlayerWindow::seekCut(double time) {
  CutSession& cut = *m_cut;
  cut.at = std::clamp(time, 0.0, std::max(0.0, cut.list.length() - 0.001));
  if (cut.oneFile) {
    cutChanged();
    return;
  }
  cut.wanted = cut.at;
  flushCutSeek();
  if (cut.panel != nullptr && cut.panel->setTime(cut.at)) {
    m_window->invalidate();
  }
  showCutPicture();
  showCutState();
}

// One at a time: a drag asks for more places than there is time to show.
void PlayerWindow::flushCutSeek() {
  CutSession& cut = *m_cut;
  MpvPlayer& engine = cut.preview.engine();
  if (cut.wanted && engine.state().path == cut.loaded && !engine.seekPending() && engine.state().canSeekTo(*cut.wanted)) {
    engine.seekTo(*std::exchange(cut.wanted, std::nullopt));
  }
}

void PlayerWindow::toggleCutPlay() {
  if (m_cut->saving.has_value() || (m_cut->panel != nullptr && (m_cut->panel->dragging() || m_cut->frame->dragging()))) {
    return;
  }
  if (m_cut->oneFile) {
    m_cut->playing = true;
    cutChanged();
    return;
  }
  m_cut->preview.engine().togglePause();
}

bool PlayerWindow::afterAnswer(std::function<void()> action) {
  if (m_cut->asking) {
    m_cut->next.push_back(std::move(action));
  }
  return m_cut->asking;
}

void PlayerWindow::askPicture(const std::filesystem::path& file, std::function<double()> ask,
                              std::function<void(double)> then) {
  if (m_cut->asking || m_cut->saving.has_value()) {
    return;
  }
  m_cut->asking = true;
  BlockingPool::instance().run<double>(file, m_cut->alive, std::move(ask),
                                       [this, revision = m_cut->list.revision(), then = std::move(then)](double time) {
                                         m_cut->asking = false;
                                         if (m_cut->list.revision() == revision && !m_cut->saving.has_value()) {
                                           then(time);
                                         }
                                         while (!m_cut->next.empty() && !m_cut->asking && !m_cut->saving.has_value()) {
                                           const auto action = std::move(m_cut->next.front());
                                           m_cut->next.pop_front();
                                           action();
                                         }
                                       });
}

void PlayerWindow::splitCut() {
  if (afterAnswer([this] { splitCut(); })) {
    return;
  }
  const CutList::Place place = m_cut->list.at(m_cut->at);
  const std::filesystem::path piece = m_cut->list.pieces()[place.piece].file;
  askPicture(piece, [file = piece, at = place.time] { return video_cut::nearestPicture(file, at); },
             [this, piece = place.piece](double time) {
               if (m_cut->list.split({.piece = piece, .time = time})) {
                 cutChanged();
               }
             });
}

void PlayerWindow::removeCutPiece() {
  CutList& list = m_cut->list;
  const std::size_t index = list.picked();
  if (m_cut->saving.has_value() || !list.remove(index)) {
    return;
  }
  m_cut->at = list.begins(std::min(index, list.pieces().size() - 1));
  cutChanged();
}

void PlayerWindow::undoCut(bool again) {
  if (!m_cut->saving.has_value() && !m_cut->frame->dragging() && (again ? m_cut->list.redo() : m_cut->list.undo())) {
    m_cut->shape = CropShape::free();
    cutChanged();
    noteCutView();
  }
}

// The piece begins or ends at the picture in the window; that picture is kept.
void PlayerWindow::endCutHere(CutList::End end) {
  if (afterAnswer([this, end] { endCutHere(end); })) {
    return;
  }
  const CutList::Place place = m_cut->list.at(m_cut->at);
  askPicture(
      m_cut->list.pieces()[place.piece].file,
      [file = m_cut->list.pieces()[place.piece].file, at = place.time, end] {
        const double here = video_cut::nearestPicture(file, at);
        return end == CutList::End::From ? here : video_cut::nextPicture(file, here, true);
      },
      [this, piece = place.piece, end, at = place.time](double time) {
        CutList& list = m_cut->list;
        list.pick(piece);
        list.hold();
        // Nothing behind it: this is the last picture.
        list.trim(piece, end, end == CutList::End::To && time <= at ? list.pieces()[piece].facts.length : time);
        m_cut->at = end == CutList::End::From ? list.begins(piece) : std::max(0.0, list.begins(piece + 1) - kPicture);
        list.settle();
        cutChanged();
      });
}

void PlayerWindow::dropCutEnd(std::size_t index, CutList::End end) {
  if (afterAnswer([this, index, end, revision = m_cut->list.revision()] {
        if (m_cut->list.revision() == revision) {
          dropCutEnd(index, end);
        }
      })) {
    return;
  }
  CutList& list = m_cut->list;
  const CutPiece& piece = list.pieces()[index];
  const double time = end == CutList::End::From ? piece.from : piece.to;
  if (list.settle() || (end == CutList::End::To && time >= piece.facts.length)) {
    cutChanged(); // where it was, or at the end of the file: no picture to look for
    return;
  }
  askPicture(piece.file, [file = piece.file, time] { return video_cut::nearestPicture(file, time); },
             [this, index, end](double at) {
               m_cut->list.trim(index, end, at);
               m_cut->at = end == CutList::End::From ? m_cut->list.begins(index) : std::max(0.0, m_cut->list.begins(index + 1) - kPicture);
               cutChanged();
             });
}

void PlayerWindow::stepCut(bool forward) {
  if (afterAnswer([this, forward] { stepCut(forward); })) {
    return;
  }
  const CutList& list = m_cut->list;
  CutList::Place place = list.at(m_cut->at);
  m_cut->preview.engine().setPaused(true);
  constexpr double kSame = 0.002;
  if (!forward && place.time <= list.pieces()[place.piece].from + kSame && place.piece > 0) {
    --place.piece; // over a join: the last picture of the piece before
    place.time = list.pieces()[place.piece].to;
  }
  const std::filesystem::path shown = list.pieces()[place.piece].file;
  askPicture(shown, [file = shown, at = place.time, forward] { return video_cut::nextPicture(file, at, forward); },
             [this, place, forward](double time) {
               const CutList& now = m_cut->list;
               const CutPiece& piece = now.pieces()[place.piece];
               if (forward && (time >= piece.to - kSame || time <= place.time)) {
                 if (place.piece + 1 < now.pieces().size()) {
                   seekCut(now.begins(place.piece + 1));
                 }
               } else {
                 seekCut(now.timeOf({.piece = place.piece, .time = time}));
               }
             });
}

void PlayerWindow::chooseClips() {
  if (m_chooser == nullptr) {
    m_chooser = std::make_unique<desk::FileChooser>(m_app.bus());
  }
  m_window->exportHandle([this](const std::string& parent) {
    if (m_window == nullptr || m_chooser == nullptr || m_cut == nullptr) {
      return;
    }
    m_chooser->openFiles(parent, i18n::tr("player.cut.add"), [this](const std::vector<fs::path>& files) {
      std::vector<std::string> paths;
      paths.reserve(files.size());
      for (const fs::path& file : files) {
        paths.push_back(file.string());
      }
      addClips(std::move(paths));
    });
  });
}

void PlayerWindow::addClips(std::vector<std::string> files) {
  if (files.empty() || m_cut == nullptr || m_cut->saving.has_value()) {
    return;
  }
  const std::vector<fs::path> paths(files.begin(), files.end());
  BlockingPool::instance().run<std::vector<video_cut::Facts>>(
      paths, m_cut->alive,
      [files] {
        std::vector<video_cut::Facts> out;
        out.reserve(files.size());
        for (const std::string& file : files) {
          out.push_back(video_cut::look(file));
        }
        return out;
      },
      [this, files](const std::vector<video_cut::Facts>& facts) {
        if (m_cut->saving.has_value()) {
          return;
        }
        const std::size_t first = m_cut->list.picked() + 1;
        bool added = false;
        for (std::size_t i = 0; i < files.size(); ++i) {
          if (facts[i].length >= CutList::kShortest) {
            m_cut->list.add(files[i], facts[i]);
            added = true;
          } else {
            toast(i18n::tr("player.cut.not-added", "name", fs::path(files[i]).filename().string()));
          }
        }
        if (added) {
          m_cut->at = m_cut->list.begins(first);
          cutChanged();
        }
      });
}

void PlayerWindow::cutMenu(float sceneX, float sceneY) {
  enum : std::int32_t { Split = 1, Remove, Earlier, Later, Add, Crop, Right, Left };
  const CutList& list = m_cut->list;
  const std::size_t picked = list.picked();
  std::vector<ContextMenuControlEntry> entries;
  entries.push_back({.id = Split, .label = i18n::tr("player.cut.split-tip"), .shortcut = "S", .enabled = list.canSplit(list.at(m_cut->at))});
  entries.push_back({.id = Remove, .label = i18n::tr("player.cut.remove"), .shortcut = i18n::tr("player.cut.delete-key"), .enabled = list.canRemove()});
  entries.push_back({.separator = true});
  if (list.pieces().size() > 1) {
    entries.push_back({.id = Earlier, .label = i18n::tr("player.cut.earlier"), .shortcut = "Alt+Left", .enabled = picked > 0});
    entries.push_back({.id = Later, .label = i18n::tr("player.cut.later"), .shortcut = "Alt+Right", .enabled = picked + 1 < list.pieces().size()});
    entries.push_back({.separator = true});
  }
  entries.push_back({.id = Add, .label = i18n::tr("player.cut.add-behind")});
  entries.push_back({.separator = true});
  entries.push_back({.id = Crop, .label = i18n::tr("player.cut.crop"), .shortcut = "C", .enabled = !m_cut->cropping});
  entries.push_back({.id = Right, .label = i18n::tr("player.cut.turn-right"), .shortcut = "R"});
  entries.push_back({.id = Left, .label = i18n::tr("player.cut.turn-left"), .shortcut = "Shift+R"});
  m_window->openContextMenu(std::move(entries), sceneX, sceneY, [this](std::int32_t id) {
    if (m_cut == nullptr) {
      return;
    }
    switch (id) {
    case Split: splitCut(); break;
    case Remove: removeCutPiece(); break;
    case Earlier:
    case Later: moveCutPiece(id == Later); break;
    case Add: chooseClips(); break;
    case Crop: cropCut(true); break;
    case Right:
    case Left: turnCut(id == Left); break;
    default: break;
    }
  });
}

void PlayerWindow::moveCutPiece(bool later) {
  CutList& list = m_cut->list;
  if (!m_cut->saving.has_value() && list.move(list.picked(), later ? 1 : -1)) {
    m_cut->at = list.begins(list.picked());
    cutChanged();
  }
}

void PlayerWindow::saveCut() {
  if (m_cut != nullptr && afterAnswer([this] { saveCut(); })) {
    return;
  }
  if (m_cut == nullptr || m_cut->saving.has_value() || !m_cut->list.changed() || m_cut->panel->dragging() || m_cut->frame->dragging()) {
    return;
  }
  cropCut(false);
  m_cut->preview.engine().setPaused(true);
  auto& saving = m_cut->saving.emplace();
  saving.began = std::chrono::steady_clock::now();
  saving.to = copyFor(m_cut->list);
  auto ended = std::make_shared<std::promise<void>>();
  saving.ended = ended->get_future();
  const std::weak_ptr<const void> alive = m_cut->alive;
  const auto progress = [this, alive, shown = std::chrono::steady_clock::time_point{}](double part) mutable {
    constexpr auto kEvery = std::chrono::milliseconds(100);
    if (const auto now = std::chrono::steady_clock::now(); now - shown >= kEvery) {
      shown = now;
      DeferredCall::callLaterIfAlive(alive, [this, part] {
        if (!m_cut->saving.has_value()) {
          return;
        }
        CutSession::Saving& running = *m_cut->saving;
        running.progress = part;
        // The first moments say little of the rest, and a short one needs no words.
        const double since = std::chrono::duration<double>(std::chrono::steady_clock::now() - running.began).count();
        const double left = part > 0.0 ? since / part * (1.0 - part) : 0.0;
        constexpr double kSoon = 8.0;
        running.left = since > 2.0 && (left > kSoon || !running.left.empty()) ? timeLeft(left) : std::string();
        showCutState();
      });
    }
  };
  std::vector<fs::path> paths{saving.to};
  for (const video_cut::Part& part : m_cut->list.parts()) {
    paths.push_back(part.file);
  }
  BlockingPool::instance().run<video_cut::Result>(
      paths, alive,
      [parts = m_cut->list.parts(), to = saving.to, progress, stop = saving.stop, ended] {
        video_cut::Result result = video_cut::write(parts, to, progress, *stop);
        ended->set_value();
        return result;
      },
      [this](const video_cut::Result& result) { cutSaved(result); });
  kLog.info("writing the copy to {}", saving.to.string());
  showCutState();
}

void PlayerWindow::cutSaved(const video_cut::Result& result) {
  using video_cut::Error;
  const fs::path to = m_cut->saving->to;
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_cut->saving->began).count();
  m_cut->saving.reset();
  if (result.error == Error::None) {
    kLog.info("copy written in {:.1f} s: {:.1f} s of the picture as it was, {:.1f} s made again", seconds, result.copied, result.made);
    dropCut(false);
    toast(i18n::tr("player.cut.saved", "name", to.filename().string()), i18n::tr("player.cut.show"),
          [this, to] { m_app.showInFolder({to.string()}); });
    m_app.scanVideos();
    return;
  }
  if (result.error != Error::Stopped) {
    kLog.warn("the copy was not written: {}", result.detail);
    toast(i18n::tr(result.error == Error::NoRoom       ? "player.cut.no-room"
                   : result.error == Error::Unreadable ? "player.cut.unreadable"
                   : result.error == Error::NoEncoder  ? "player.cut.no-encoder"
                                                       : "player.cut.failed"));
  }
  showCutState();
}

void PlayerWindow::takeEarlyKeys() {
  if (m_cut->panel == nullptr) {
    return;
  }
  for (const KeyboardEvent& event : std::exchange(m_cut->early, {})) {
    if (m_cut != nullptr) {
      cutKey(event);
    }
  }
}

bool PlayerWindow::cutKey(const KeyboardEvent& event) {
  const InputDispatcher& input = m_window->input();
  const InputArea* focus = input.focusedArea();
  const bool onButton = focus != nullptr && InputDispatcher::focusVisible() && (m_cut->panel == nullptr || !m_cut->panel->isStrip(focus));
  const bool onFrame = m_cut->frame != nullptr && m_cut->cropping && focus == m_cut->frame->area();
  const bool ctrl = (event.modifiers & KeyMod::Ctrl) != 0;
  const bool shift = (event.modifiers & KeyMod::Shift) != 0;
  const bool alt = (event.modifiers & KeyMod::Alt) != 0;
  const auto once = [&event](auto&& action) {
    if (event.pressed && !event.repeat) {
      action();
    }
    return true;
  };
  const auto held = [&event](auto&& action) {
    if (event.pressed) {
      action();
    }
    return true;
  };
  if (m_cut->cropping && (event.sym == XKB_KEY_Escape || (KeySymbol::isEnter(event.sym) && (onFrame || !onButton)))) {
    return once([this] { cropCut(false); });
  }
  if (event.sym == XKB_KEY_Escape) {
    return once([this] { leaveCut(); });
  }
  if (m_cut->panel == nullptr) {
    m_cut->early.push_back(event);
    return true;
  }
  if (ctrl) {
    switch (event.sym) {
    case XKB_KEY_z:
    case XKB_KEY_Z: return held([this, shift] { undoCut(shift); });
    case XKB_KEY_y: return held([this] { undoCut(true); });
    case XKB_KEY_s: return once([this] { saveCut(); });
    default: break;
    }
  } else if (alt) {
    if (event.sym == XKB_KEY_Left || event.sym == XKB_KEY_Right) {
      return once([this, later = event.sym == XKB_KEY_Right] { moveCutPiece(later); });
    }
  } else {
    switch (event.sym) {
    case XKB_KEY_space:
      if (!onButton) {
        return once([this] { toggleCutPlay(); });
      }
      break;
    case XKB_KEY_Left:
    case XKB_KEY_Right:
      return held([this, shift, onFrame, repeat = event.repeat, forward = event.sym == XKB_KEY_Right] {
        if (m_cut->saving.has_value()) {
          return;
        }
        if (onFrame) {
          nudgeCrop(forward ? 1.0F : -1.0F, 0.0F, shift, repeat);
        } else if (shift) {
          seekCut(m_cut->at + (forward ? 1.0 : -1.0));
        } else if (!repeat || !m_cut->asking) { // a held key stops where it is let go
          stepCut(forward);
        }
      });
    case XKB_KEY_Home: return once([this] { seekCut(0.0); });
    case XKB_KEY_End: return once([this] { seekCut(m_cut->list.length()); });
    case XKB_KEY_s: return once([this] { splitCut(); });
    case XKB_KEY_Delete:
    case XKB_KEY_BackSpace: return once([this] { removeCutPiece(); });
    case XKB_KEY_Up:
    case XKB_KEY_Down:
      if (onFrame) {
        return held([this, shift, repeat = event.repeat, down = event.sym == XKB_KEY_Down] { nudgeCrop(0.0F, down ? 1.0F : -1.0F, shift, repeat); });
      }
      break;
    case XKB_KEY_c:
      return once([this] {
        cropCut(!m_cut->cropping);
        if (m_cut->cropping) {
          m_window->input().setFocus(m_cut->frame->area()); // the arrows move it
        }
      });
    case XKB_KEY_r:
    case XKB_KEY_R: return once([this, shift] { turnCut(shift); });
    case XKB_KEY_i: return once([this] { endCutHere(CutList::End::From); });
    case XKB_KEY_o: return once([this] { endCutHere(CutList::End::To); });
    default: break;
    }
  }
  return false;
}
