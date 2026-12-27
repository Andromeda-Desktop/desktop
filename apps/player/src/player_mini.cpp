#include "core/input/key_symbols.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "lyrics_view.h"
#include "mini_player.h"
#include "platform/input_events.h"
#include "player_app.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>

// The small window for music. It opens where the picture in picture of a video does and stays over the other windows.
// The main window can be closed meanwhile: the music goes on.
namespace {
  constexpr Logger kLog("player");
  constexpr auto kToolsCheck = std::chrono::milliseconds(300); // how soon the tools go after the pointer
  constexpr auto kToolsHold = std::chrono::seconds(3);         // after a tap or a key: no pointer rests on the window
  constexpr auto kIdleHold = std::chrono::milliseconds(500);   // between two lists nothing is loaded for a moment
} // namespace

void PlayerWindow::openMini() {
  AppWindow& mini = m_app.addWindow({
      .appId = m_app.info().id + ".PiP",
      .title = i18n::tr("player.mini.title"),
      .stateKey = "mini",
      .width = static_cast<std::uint32_t>(MiniPlayer::kWidth),
      .height = static_cast<std::uint32_t>(MiniPlayer::kHeight),
      .minWidth = static_cast<std::uint32_t>(MiniPlayer::kLeastWidth),
      .minHeight = static_cast<std::uint32_t>(MiniPlayer::kLeastHeight),
      .material = AppWindow::Material::Glass,
      .header = false,
      .contentFollowsSize = true,
  });
  m_mini = &mini;
  m_miniLeaving = false;
  mini.setContentBuilder([this](Renderer& /*renderer*/, float width, float height) { return buildMini(width, height); });
  mini.setFirstKeyHandler([this](const KeyboardEvent& event) {
    if (event.pressed && !event.repeat && KeySymbol::isTab(event.sym)) {
      showMiniTools(kToolsHold); // the keys reach only what shows
    }
    return heldSwitch(event);
  });
  if (!mini.open()) {
    m_app.closeWindow(mini);
    return;
  }
  kLog.debug("small window on");
  showMiniState();
}

void PlayerWindow::showMiniState() {
  if (m_playingBar != nullptr && m_playingBar->setState(barState())) {
    m_window->invalidate();
  }
}

void PlayerWindow::leaveMini(const std::string& activationToken) {
  if (m_mini != nullptr && !m_miniLeaving) {
    const std::string token = activationToken.empty() ? m_mini->activationToken() : activationToken;
    closeMini();
    if (m_miniLeaving) {
      m_window->activate(token);
    }
  }
}

void PlayerWindow::closeMini() {
  if (m_mini == nullptr || std::exchange(m_miniLeaving, true)) {
    return;
  }
  if (m_window == nullptr) {
    AppWindow& main = createWindow();
    if (!main.open()) {
      m_miniLeaving = false;
      m_app.closeWindow(main);
      return;
    }
  }
  m_app.closeWindow(*m_mini);
}

// Closed by hand it is the end of the music, as a closed player is.
void PlayerWindow::miniClosed() {
  m_hideMiniTools.stop();
  m_miniIdle.stop();
  m_mini = nullptr;
  m_miniView = nullptr;
  m_miniTools = false;
  m_miniToolsMix = 0.0F;
  m_miniToolsAnim = 0;
  if (!std::exchange(m_miniLeaving, false)) {
    mpv().setPaused(true);
  }
  kLog.debug("small window off");
  showMiniState();
}

std::unique_ptr<Node> PlayerWindow::buildMini(float width, float height) {
  const float s = m_mini->uiScale();
  std::unique_ptr<LyricsView> words;
  if (height >= MiniPlayer::kLyricsFrom * s) {
    LyricsView::Host host = lyricsHost();
    host.over = [this] { showMiniTools(kToolsCheck); };
    words = std::make_unique<LyricsView>(std::move(host), s, LyricsView::Size::Small);
  }
  auto player = std::make_unique<MiniPlayer>(s, std::move(words), MiniPlayer::Host{
      .previous = [this] { mpv().previous(); },
      .playPause = [this] { mpv().togglePause(); },
      .next = [this] { mpv().next(); },
      .seek = [this](double part) {
        if (mpv().state().canScrub()) {
          mpv().seekTo(part * mpv().state().duration);
        }
      },
      .lyrics = [this] { toggleMiniLyrics(); },
      .restore = [this] { requestPip(); },
      .close = [this] { m_app.closeWindow(*m_mini); },
      .over = [this] { showMiniTools(kToolsCheck); },
  });
  m_miniView = player.get();
  player->setSize(width, height);
  auto area = ui::inputArea({.width = width, .height = height});
  letMove(*area, *m_mini, s, {.click = [this] { showMiniTools(kToolsHold); }, .twice = [this] { requestPip(); },
                              .motion = [this] { showMiniTools(kToolsCheck); }});
  area->setOnEnter([this](const auto&) { showMiniTools(kToolsCheck); });
  area->addChild(std::move(player));
  syncMini(true);
  syncLyrics();
  m_miniView->showTools(m_miniToolsMix);
  return area;
}

void PlayerWindow::syncMini(bool seeked) {
  if (m_mini == nullptr || m_miniView == nullptr) {
    return;
  }
  const MpvPlayer::State& st = mpv().state();
  if (st.hasVideo) {
    closeMini(); // a video has a small window of its own
    return;
  }
  if (st.idle) {
    if (!m_miniIdle.active()) {
      m_miniIdle.start(kIdleHold, [this] {
        if (mpv().state().idle) {
          closeMini();
        }
      });
    }
    return;
  }
  m_miniIdle.stop();
  if (m_miniView->setSong(nowPlaying())) {
    m_mini->updateInPlace([](Renderer&) {});
  }
  const PlayingBar::State bar = barState();
  bool changed = m_miniView->setState({.playing = bar.playing, .hasNext = bar.hasNext, .canSeek = st.canScrub()});
  if (seeked || (!holdsLastFile() && !mpv().seekPending())) {
    changed |= m_miniView->setPlace(st.progress().fraction());
  }
  if (changed) {
    m_mini->invalidate();
  }
}

void PlayerWindow::toggleMiniLyrics() {
  if (m_mini == nullptr || m_miniView == nullptr) {
    return;
  }
  const bool words = m_miniView->lyrics() != nullptr;
  const auto width = std::max(static_cast<std::uint32_t>(MiniPlayer::kLeastWidth),
                              static_cast<std::uint32_t>(std::lround(m_miniView->width() / m_mini->uiScale())));
  (void)m_mini->requestSize(width, static_cast<std::uint32_t>(words ? MiniPlayer::kHeight : MiniPlayer::kLyricsHeight));
}

void PlayerWindow::showMiniTools(std::chrono::milliseconds hold) {
  if (m_mini == nullptr || m_miniView == nullptr) {
    return;
  }
  m_hideMiniTools.start(hold, [this] {
    const auto keyed = [this] { return InputDispatcher::focusVisible() && m_mini->input().focusedArea() != nullptr; };
    if (m_mini->input().hoveredArea() != nullptr || m_miniView == nullptr || m_miniView->seeking() || keyed()) {
      showMiniTools(kToolsCheck);
    } else {
      fadeMiniTools(false);
    }
  });
  if (!m_miniTools) {
    fadeMiniTools(true);
  }
}

void PlayerWindow::fadeMiniTools(bool in) {
  m_miniTools = in;
  m_miniToolsAnim = m_mini->animations().drive(
      m_miniToolsAnim, m_miniToolsMix, in ? 1.0F : 0.0F, Style::spring(in ? Tokens::springFade : Tokens::springFadeOut),
      [this](float mix) {
        m_miniToolsMix = mix;
        if (m_mini != nullptr && m_miniView != nullptr) {
          m_miniView->showTools(mix);
          m_mini->invalidate();
        }
      },
      [this] { m_miniToolsAnim = 0; });
  m_mini->invalidate();
}
