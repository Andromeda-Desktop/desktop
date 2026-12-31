#include "bar/bar_widget_config.h"
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "dbus/logind/power_config_service.h"
#include "i18n/i18n.h"
#include "idle/idle_inhibitor.h"
#include "shell/bar/widgets/stats_widget.h"
#include "shell/settings/bar_shown_lanes.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_content_displays.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_content_games.h"
#include "shell/settings/settings_window.h"
#include "compositors/shortcut_actions.h"
#include "system/game_tools.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "system/brightness_service.h"
#include "system/window_rules_service.h"
#include "ui/controls/label.h"
#include "ui/controls/slider.h"
#include "ui/dialogs/file_dialog.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string_view>

namespace {

  constexpr int kDisplayConfirmSeconds = 15;
  // An output change on the compositor's side makes a configuration fail. After these tries the next display that comes
  // or goes starts them again.
  constexpr int kDisplayUndoTries = 10;
  constexpr std::chrono::milliseconds kDisplayUndoRetry{1000};
  // The compositor lays a new display out itself first.
  constexpr std::chrono::milliseconds kDisplayUndoAfterPlug{500};

  std::vector<OutputHeadConfig> currentDisplayConfigs(const OutputManagement& outputs) {
    std::vector<OutputHeadConfig> configs;
    configs.reserve(outputs.heads().size());
    for (const OutputHead& head : outputs.heads()) {
      configs.push_back(OutputManagement::currentConfig(head));
    }
    return configs;
  }

  // An edit survives a state change only while its head and mode still exist.
  bool editsStillValid(const std::vector<OutputHeadConfig>& edits, const OutputManagement& outputs) {
    const auto& heads = outputs.heads();
    if (edits.size() != heads.size()) {
      return false;
    }
    for (std::size_t i = 0; i < heads.size(); ++i) {
      if (edits[i].name != heads[i].name
          || (edits[i].mode != nullptr && !std::ranges::contains(heads[i].modes, edits[i].mode, &OutputMode::handle))) {
        return false;
      }
    }
    return true;
  }

} // namespace

bool SettingsWindow::hasPendingDisplayEdits() const {
  return m_outputManagement != nullptr && m_outputManagement->ready()
      && m_displayEdits != currentDisplayConfigs(*m_outputManagement);
}

void SettingsWindow::bindDisplays() {
  if (m_outputManagement == nullptr && m_wayland != nullptr) {
    m_colorProfiles = settings::installedColorProfiles();
    const auto [name, version] = m_wayland->outputManagerGlobal();
    m_outputManagement =
        std::make_unique<OutputManagement>(m_wayland->registry(), name, version, [this]() { onDisplaysChanged(); });
    if (const auto [mirrorName, mirrorVersion] = m_wayland->desktopOutputGlobal(); mirrorName != 0) {
      m_mirrorControl = std::make_unique<MirrorControl>(m_wayland->registry(), mirrorName, mirrorVersion, [this]() {
        m_displayError = m_mirrorControl->lastFailure();
        requestContentRebuild();
      });
    }
  }
}

void SettingsWindow::addDisplaysContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  if (m_buildPart != "displays") {
    return;
  }
  bindDisplays();

  const PowerConfigService* powerConfig = m_powerConfigProvider ? m_powerConfigProvider() : nullptr;
  BrightnessService* brightness = m_brightnessProvider ? m_brightnessProvider() : nullptr;
  settings::SettingsControlFactory factory(contentContext());
  settings::addSettingsDisplays(
      *m_contentContainer,
      settings::SettingsDisplaysContext{
          .scale = scale,
          .outputs = m_outputManagement.get(),
          .mirrors = m_mirrorControl.get(),
          .edits = m_displayEdits,
          .confirmSecondsLeft = m_displayConfirmSecondsLeft,
          .confirmLabelOut = &m_displayConfirmLabel,
          .error = m_displayError,
          .note = m_displayNote,
          .footer = m_pageFooter,
          .selected = m_selectedDisplay,
          .select =
              [this](std::string name) {
                m_selectedDisplay = std::move(name);
                requestContentRebuild();
              },
          .edit = [this](OutputHeadConfig config) { editDisplay(std::move(config)); },
          .keep = [this]() { finishDisplayConfirm(/*keep=*/true); },
          .revert = [this]() { finishDisplayConfirm(/*keep=*/false); },
          .setMirror =
              [this](std::string target, std::string source) {
                const auto mirrored = m_mirrorControl->mirrors().find(target);
                std::string before = mirrored != m_mirrorControl->mirrors().end() ? mirrored->second : "";
                changeAndAsk(target, std::move(before), std::nullopt, [this, target, source] {
                  showOnDisplay(target, source);
                });
              },
          .setProperty =
              [this](std::string target, std::string key, std::string value) {
                if (m_mirrorControl == nullptr) {
                  return;
                }
                const std::string before = m_mirrorControl->property(target, key);
                const auto set = [this, target, key, value] { m_mirrorControl->setProperty(target, key, value); };
                // HDR can leave a screen black; the other properties cannot.
                if (key == "hdr" && !before.empty()) {
                  changeAndAsk(target, std::nullopt, before, set);
                } else {
                  set();
                }
              },
          .lidKeepAwake = m_idleInhibitor != nullptr && m_idleInhibitor->lidKeepAwake(),
          .lidKeepAwakeAvailable = m_idleInhibitor != nullptr && m_idleInhibitor->lidAvailable(),
          .setLidKeepAwake =
              [this](bool on) {
                if (m_idleInhibitor != nullptr) {
                  m_idleInhibitor->setLidKeepAwake(on);
                }
                requestContentRebuild();
              },
          .lidIgnoredByPolicy = powerConfig != nullptr
              && powerConfig->state().lidBattery == "ignore"
              && (powerConfig->state().lidPower.empty() ? powerConfig->state().lidBattery
                                                        : powerConfig->state().lidPower)
                  == "ignore",
          .rows = shownRows(),
          .factory = &factory,
          .renderer = &m_surface->renderTarget().renderer(),
          .wallpaper = pictureWallpaper(),
          .brightness = brightness,
          .setBrightness =
              [brightness](const std::string& id, double value) {
                if (brightness != nullptr) {
                  brightness->setBrightness(id, static_cast<float>(value));
                }
              },
          .colorProfiles = m_colorProfiles,
          .addColorProfile = [this](std::string target) { addColorProfile(std::move(target)); },
          .brightnessSlider = &m_displayBrightness,
          .page = &m_displaysPage,
          .highlight = m_highlightKey,
          .rebuild = [this] { requestContentRebuild(); },
      }
  );
}

void SettingsWindow::addColorProfile(std::string target) {
  FileDialogOptions options;
  options.title = i18n::tr("settings.displays.color-add-title");
  options.extensions = {".icc", ".icm"};
  const auto tell = [this](std::string_view key) {
    m_displayError = i18n::tr(key);
    requestContentRebuild();
  };
  const bool opened = FileDialog::open(
      std::move(options), [this, tell, target = std::move(target)](std::optional<std::filesystem::path> file) {
        if (!file) {
          // The list still shows "Add a file" as picked.
          requestContentRebuild();
          return;
        }
        using Added = std::expected<std::filesystem::path, settings::ColorProfileProblem>;
        BlockingPool::instance().run<Added>(
            *file, m_aliveGuard,
            [from = *file, folder = settings::ownColorProfiles()] { return settings::addColorProfile(from, folder); },
            [this, tell, target](const Added& added) {
              if (!added) {
                tell(
                    added.error() == settings::ColorProfileProblem::NotAProfile
                        ? "settings.displays.color-not-a-profile"
                        : "settings.displays.color-not-saved"
                );
                return;
              }
              m_displayError.clear();
              m_colorProfiles = settings::installedColorProfiles();
              if (m_mirrorControl != nullptr) {
                m_mirrorControl->setProperty(target, "color_profile", added->string());
              }
              requestContentRebuild();
            }
        );
      }
  );
  if (!opened) {
    tell("settings.displays.color-not-opened");
  }
}

void SettingsWindow::onBrightnessChanged() {
  if (!isOpen() || m_displayBrightness == nullptr || m_outputManagement == nullptr || m_displayBrightness->dragging()) {
    return;
  }
  const BrightnessService* brightness = m_brightnessProvider ? m_brightnessProvider() : nullptr;
  const auto& heads = m_outputManagement->heads();
  const auto selected = std::ranges::find(heads, m_selectedDisplay, &OutputHead::name);
  const auto head = selected != heads.end() ? selected : heads.begin();
  const BrightnessDisplay* display =
      brightness != nullptr && head != heads.end() ? brightness->findDisplay(head->name) : nullptr;
  if (display != nullptr) {
    m_displayBrightness->setValue(display->brightness);
  }
}

void SettingsWindow::onDisplaysChanged() {
  std::vector<OutputHeadConfig> current = currentDisplayConfigs(*m_outputManagement);
  if (!m_outputManagement->ready() || !editsStillValid(m_displayEdits, *m_outputManagement)) {
    m_displayEdits = current;
  } else {
    // A head the user has not touched follows the server, which may apply one configuration over several events.
    for (std::size_t i = 0; i < current.size(); ++i) {
      if (i >= m_displayBaseline.size() || m_displayBaseline[i].name != current[i].name) {
        m_displayEdits[i] = current[i];
      } else {
        m_displayEdits[i] = settings::editAfterChange(m_displayEdits[i], m_displayBaseline[i], current[i]);
      }
    }
  }
  m_displayBaseline = std::move(current);
  std::vector<std::uint64_t> connected;
  for (const OutputHead& head : m_outputManagement->heads()) {
    connected.push_back(head.id);
  }
  if (std::exchange(m_displayHeads, connected) != connected && !m_displayUndo.empty()) {
    m_displayUndoTries = 0;
    m_displayUndoTimer.start(kDisplayUndoAfterPlug, [this] { undoDisplays(); });
  }
  requestContentRebuild();
}

void SettingsWindow::editDisplay(OutputHeadConfig config) {
  const auto it = std::ranges::find(m_displayEdits, config.name, &OutputHeadConfig::name);
  if (it == m_displayEdits.end()) {
    return;
  }
  m_displayError.clear();
  m_displayNote.clear();
  // Every change applies at once; while one is on its way the controls keep what the screens have.
  if (!m_outputManagement->busy()) {
    *it = std::move(config);
    if (hasPendingDisplayEdits()) {
      applyDisplays(m_displayEdits);
    }
  }
  requestContentRebuild();
}

void SettingsWindow::applyDisplays(std::vector<OutputHeadConfig> config) {
  if (m_outputManagement == nullptr) {
    return;
  }
  for (OutputHeadConfig& headConfig : config) {
    if (!headConfig.enabled) {
      continue;
    }
    if (headConfig.scale <= 0.0) {
      headConfig.scale = 1.0;
    }
    if (headConfig.mode == nullptr) {
      const auto& heads = m_outputManagement->heads();
      if (const auto headIt = std::ranges::find(heads, headConfig.name, &OutputHead::name);
          headIt != heads.end() && !headIt->modes.empty()) {
        const auto pref = std::ranges::find_if(headIt->modes, &OutputMode::preferred);
        headConfig.mode = (pref != headIt->modes.end() ? &*pref : &headIt->modes.front())->handle;
      }
    }
  }
  std::vector<settings::DisplayBefore> before;
  for (const OutputHead& head : m_outputManagement->heads()) {
    // A panel that a closed lid holds off is off for the lid: going back leaves it as it is then.
    if (m_mirrorControl == nullptr || m_mirrorControl->property(head.name, "lid_hold") != "1") {
      before.push_back(settings::displayBefore(head));
    }
  }
  // Written before the Apply: the picture may be gone right after it. A display that still has to go back from an
  // earlier Apply keeps that place.
  std::vector<settings::DisplayBefore> earlier = m_displayUndo;
  m_displayUndo = settings::joinedDisplays(earlier, before);
  saveDisplayUndo();
  const auto forget = [this, earlier = std::move(earlier)] {
    m_displayUndo = earlier;
    saveDisplayUndo();
  };
  // A change made while the question stands asks again; going back still returns to before the first.
  const bool asked = m_displayConfirmSecondsLeft > 0;
  m_displayConfirmTimer.stop();
  m_displayConfirmSecondsLeft = 0;
  const bool sent = m_outputManagement->apply(
      config, /*testOnly=*/false,
      [this, forget, asked, tried = config](OutputApplyResult result) {
        // What the screens have now is what the controls show.
        m_displayEdits = currentDisplayConfigs(*m_outputManagement);
        m_displayBaseline = m_displayEdits;
        if (result == OutputApplyResult::Succeeded) {
          m_displayTried = tried;
          startDisplayConfirm();
        } else {
          forget();
          m_displayError = i18n::tr(
              result == OutputApplyResult::Failed ? "settings.displays.failed" : "settings.displays.cancelled"
          );
          if (asked) {
            startDisplayConfirm();
          }
        }
        // Closing the window goes back.
        if (!isOpen() && m_displayConfirmSecondsLeft > 0) {
          finishDisplayConfirm(/*keep=*/false);
          return;
        }
        requestContentRebuild();
        releaseDisplaysAfterClose();
      }
  );
  if (!sent) {
    forget();
    if (asked) {
      startDisplayConfirm();
    }
    m_displayError = i18n::tr("settings.displays.busy");
    requestContentRebuild();
  }
}

void SettingsWindow::startDisplayConfirm() {
  m_displayConfirmSecondsLeft = kDisplayConfirmSeconds;
  m_displayConfirmTimer.startRepeating(std::chrono::seconds(1), [this]() {
    if (--m_displayConfirmSecondsLeft <= 0) {
      finishDisplayConfirm(/*keep=*/false);
      return;
    }
    if (m_displayConfirmLabel != nullptr && m_surface != nullptr) {
      m_displayConfirmLabel->setText(
          i18n::tr("settings.displays.confirm-countdown", "seconds", std::to_string(m_displayConfirmSecondsLeft))
      );
      m_surface->requestLayout();
    } else {
      requestContentRebuild();
    }
  });
}

void SettingsWindow::showOnDisplay(const std::string& target, const std::string& source) {
  if (source.empty()) {
    m_mirrorControl->clearMirror(target);
  } else {
    m_mirrorControl->setMirror(target, source);
  }
}

// The compositor saves mirroring and HDR itself, so their way back goes to the state file first, as an Apply's does.
void SettingsWindow::changeAndAsk(
    const std::string& target, std::optional<std::string> mirrorBefore, std::optional<std::string> hdrBefore,
    const std::function<void()>& change
) {
  if (m_outputManagement == nullptr || m_outputManagement->busy()) {
    requestContentRebuild();
    return;
  }
  const auto& heads = m_outputManagement->heads();
  const auto head = std::ranges::find(heads, target, &OutputHead::name);
  if (head == heads.end()) {
    return;
  }
  settings::DisplayBefore before = settings::displayBefore(*head);
  before.mirrorOf = std::move(mirrorBefore);
  before.hdr = std::move(hdrBefore);
  m_displayUndo = settings::joinedDisplays(std::move(m_displayUndo), {std::move(before)});
  saveDisplayUndo();
  // "Keep" forgets what the question was about.
  if (!std::ranges::contains(m_displayTried, target, &OutputHeadConfig::name)) {
    m_displayTried.push_back(OutputManagement::currentConfig(*head));
  }
  change();
  m_displayError.clear();
  m_displayNote.clear();
  startDisplayConfirm();
  requestContentRebuild();
}

void SettingsWindow::finishDisplayConfirm(bool keep) {
  m_displayConfirmTimer.stop();
  m_displayConfirmSecondsLeft = 0;
  if (keep) {
    std::erase_if(m_displayUndo, [this](const settings::DisplayBefore& display) {
      return std::ranges::contains(m_displayTried, display.config.name, &OutputHeadConfig::name);
    });
    m_displayTried.clear();
    saveDisplayUndo();
  } else {
    m_displayUndoTries = 0;
    undoDisplays();
  }
  requestContentRebuild();
  releaseDisplaysAfterClose();
}

void SettingsWindow::saveDisplayUndo() {
  if (m_config != nullptr) {
    m_config->setStateString("displays", "undo", settings::displayUndoText(m_displayUndo));
  }
}

void SettingsWindow::undoDisplays() {
  m_displayUndoTimer.stop();
  if (m_displayConfirmSecondsLeft != 0 || m_outputManagement == nullptr) {
    return;
  }
  std::vector<OutputHeadConfig> due = settings::connectedDisplays(m_displayUndo, m_outputManagement->heads());
  if (due.empty()) {
    return;
  }
  for (const settings::DisplayBefore& display : settings::connectedEntries(m_displayUndo, m_outputManagement->heads())) {
    if ((!display.mirrorOf && !display.hdr) || m_mirrorControl == nullptr) {
      continue;
    }
    if (!m_mirrorControl->ready()) {
      retryUndoDisplays();
      return;
    }
    if (display.mirrorOf) {
      showOnDisplay(display.config.name, *display.mirrorOf);
    }
    if (display.hdr) {
      m_mirrorControl->setProperty(display.config.name, "hdr", *display.hdr);
    }
  }
  due = settings::revertedDisplays(std::move(due), m_displayTried, currentDisplayConfigs(*m_outputManagement));
  const bool sent = m_outputManagement->apply(due, /*testOnly=*/false, [this, due](OutputApplyResult result) {
    if (result == OutputApplyResult::Succeeded) {
      std::erase_if(m_displayUndo, [&due](const settings::DisplayBefore& display) {
        return std::ranges::contains(due, display.config.name, &OutputHeadConfig::name);
      });
      m_displayTried.clear();
      saveDisplayUndo();
      m_displayError.clear();
      m_displayNote = i18n::tr("settings.displays.reverted");
      requestContentRebuild();
      releaseDisplaysAfterClose();
    } else {
      retryUndoDisplays();
    }
  });
  if (!sent) {
    retryUndoDisplays();
  }
}

void SettingsWindow::retryUndoDisplays() {
  if (++m_displayUndoTries < kDisplayUndoTries) {
    m_displayUndoTimer.start(kDisplayUndoRetry, [this] { undoDisplays(); });
    return;
  }
  m_displayError = i18n::tr("settings.displays.failed");
  requestContentRebuild();
}

void SettingsWindow::releaseDisplaysAfterClose() {
  // Deferred: the caller may be inside an OutputManagement callback.
  DeferredCall::callLaterIfAlive(m_aliveGuard, [this] {
    if (isOpen() || displaysInUse() || (m_outputManagement != nullptr && m_outputManagement->busy())) {
      return;
    }
    m_outputManagement.reset();
    m_mirrorControl.reset();
    m_displayEdits.clear();
    m_displayBaseline.clear();
  });
}

std::string SettingsWindow::shownChord(const std::function<bool(const std::string& action)>& isIt) const {
  if (m_compositorSettings == nullptr) {
    return {};
  }
  const auto& binds = m_compositorSettings->keybinds();
  const auto bind = std::ranges::find_if(binds, [&](const CompositorKeybind& item) { return isIt(item.action); });
  std::string chord = bind != binds.end() ? bind->chord : std::string();
  if (chord.starts_with("Mod+")) {
    chord.replace(0, 3, "Super");
  }
  if (const std::size_t last = chord.rfind('+') + 1; last + 1 == chord.size()) {
    chord[last] = static_cast<char>(std::toupper(static_cast<unsigned char>(chord[last])));
  }
  return chord;
}

void SettingsWindow::addGamesContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  if (m_buildPart != "games" || m_config == nullptr) {
    return;
  }
  bindDisplays();
  using settings::GameFeel;
  const auto stored = [this](std::string_view key) { return m_config->stateStringArray("games", key).value_or({}); };
  std::vector<std::string> outputs;
  if (m_mirrorControl != nullptr && m_mirrorControl->ready()) {
    for (const auto& head : m_outputManagement->heads()) {
      if (m_mirrorControl->reports(head.name, "tearing")) {
        outputs.push_back(head.name);
      }
    }
  }
  settings::SettingsGamesContext page{
      .scale = scale,
      .renderer = &m_surface->renderTarget().renderer(),
      .openShortcuts = [this] { navigateTo("shortcuts"); },
  };
  if (!outputs.empty()) {
    const bool atOnce = std::ranges::all_of(outputs, [this](const std::string& name) {
      return m_mirrorControl->property(name, "tearing") == "true";
    });
    page.feel = !m_config->stateString("games", "usual_limit").value_or("").empty() ? GameFeel::Cool
        : atOnce                                                                   ? GameFeel::Fast
                                                                                   : GameFeel::Smooth;
    // The line under the choices says only what the compositor reports.
    const bool anyAtOnce = std::ranges::any_of(outputs, [this](const std::string& name) {
      return m_mirrorControl->property(name, "tearing") == "true";
    });
    page.onNow = i18n::tr(
        atOnce      ? "settings.games-page.on-at-once"
        : anyAtOnce ? "settings.games-page.on-some"
                    : "settings.games-page.on-whole"
    );
    if (const auto held = m_gameLimitHeld ? m_gameLimitHeld() : std::nullopt) {
      page.onNow += " · " + i18n::tr("settings.games-page.on-limit", "game", held->first, "limit",
                                     std::to_string(std::lround(held->second)));
    }
    if (m_gameFastAsked && !m_mirrorControl->lastFailure().empty()) {
      page.refused = i18n::tr("settings.games-page.fast-refused", "reason", m_mirrorControl->lastFailure());
    }
  }
  page.setFeel = [this, outputs](GameFeel feel) {
    m_gameFastAsked = feel == GameFeel::Fast;
    (void)m_config->setStateString("games", "usual_limit", feel == GameFeel::Cool ? "60" : "");
    for (const std::string& name : outputs) {
      m_mirrorControl->setProperty(name, "tearing", feel == GameFeel::Fast ? "true" : "");
    }
    if (m_gameLimitsChanged) {
      m_gameLimitsChanged();
    }
    requestContentRebuild();
  };

  const Config& cfg = m_config->config();
  const auto showsStats = [&cfg](const std::string& name) {
    const auto widget = cfg.features.get<BarWidgets>().byName.find(name);
    return name == "stats" || (widget != cfg.features.get<BarWidgets>().byName.end() && widget->second.type == "stats");
  };
  for (const BarConfig& bar : bars(cfg)) {
    for (const char* lane : {"start", "center", "end"}) {
      const auto shown = settings::shownLane(cfg, {"bar", bar.name, lane});
      const auto stats = std::ranges::find_if(shown, showsStats);
      if (page.values || stats == shown.end()) {
        continue;
      }
      const auto widget = cfg.features.get<BarWidgets>().byName.find(*stats);
      const std::vector<std::string> usual = StatsWidget::Options{}.showInGame;
      const settings::SettingsContentContext calls = contentContext();
      page.values = settings::StatsValueRows{
          .keys = widget != cfg.features.get<BarWidgets>().byName.end()
              ? widget->second.getStringList("game_values", usual)
              : usual,
          .game = true,
          .path = {"widget", *stats, "game_values"},
          .scale = scale,
          .setOverride = calls.setOverride,
          .changed = [this] { requestContentRebuild(); },
      };
    }
  }

  page.toolsChord = shownChord([](const std::string& action) { return settings::shellCommand(action) == "game-tools"; });

  const auto entries = desktopEntriesSnapshot();
  const auto limits = stored("frame_limits");
  const auto addGame = [&page, &limits](const std::string& appId, const std::string& title) {
    page.games.push_back({.appId = appId, .title = title,
                          .limit = game_tools::keptLimit(limits, appId).value_or("")});
  };
  // An added app goes by its own name: the title of its window is whatever it showed last.
  const auto nameOf = [this, &entries](const std::string& appId, const std::string& title) {
    if (m_windowRules != nullptr && m_windowRules->own(appId).game == true) {
      const auto entry = app_identity::findDesktopEntry(appId, *entries);
      return entry && !entry->name.empty() ? entry->name : appId;
    }
    return title;
  };
  for (const auto& game : game_tools::playedGames(stored("played"))) {
    addGame(game.appId, nameOf(game.appId, game.title));
  }
  const auto changeRule = [this](const std::string& appId, const std::function<void(WindowRuleSettings&)>& change) {
    WindowRuleSettings rule = m_windowRules->own(appId);
    change(rule);
    m_gameRuleFailed.clear();
    m_windowRules->set(appId, rule, [this](const std::string& reason) {
      m_gameRuleFailed = reason;
      requestContentRebuild();
    });
  };
  const auto setGame = [changeRule](const std::string& appId, std::optional<bool> game) {
    changeRule(appId, [game](WindowRuleSettings& rule) { rule.game = game; });
  };
  if (m_windowRules != nullptr && m_windowRules->ready()) {
    page.setTearing = [changeRule](const std::string& appId, std::optional<bool> tearing) {
      changeRule(appId, [tearing](WindowRuleSettings& rule) { rule.tearing = tearing; });
    };
    page.setShowFps = [changeRule](const std::string& appId, bool on) {
      changeRule(appId, [on](WindowRuleSettings& rule) {
        rule.showFps = on ? std::optional(true) : std::nullopt;
      });
    };
    std::vector<std::string> listed;
    for (const auto& game : page.games) {
      listed.push_back(game.appId);
    }
    for (const WindowRuleInfo& rule : m_windowRules->rules()) {
      if (rule.file.empty() && rule.apps.size() == 1 && rule.settings.game == true
          && !std::ranges::contains(listed, rule.apps.front())) {
        listed.push_back(rule.apps.front());
        addGame(rule.apps.front(), nameOf(rule.apps.front(), rule.apps.front()));
      }
    }
    for (auto& game : page.games) {
      const WindowRuleSettings rule = m_windowRules->own(game.appId);
      game.tearing = rule.tearing;
      game.showFps = rule.showFps.value_or(false);
    }
    page.add = [this, setGame, listed] {
      const auto offered = desktopEntriesSnapshot();
      std::vector<std::string> taken; // the picker goes by entry ids, the list by window app ids
      for (const DesktopEntry& entry : *offered) {
        if (std::ranges::contains(listed, windowAppId(entry))) {
          taken.push_back(entry.id);
        }
      }
      openSearchPickerPopup(settings::appPickerRequest(
          *offered, taken,
          [this, setGame](const std::string& id) {
            const auto apps = desktopEntriesSnapshot();
            const auto entry = std::ranges::find(*apps, id, &DesktopEntry::id);
            if (entry != apps->end()) {
              setGame(windowAppId(*entry), true);
            }
          }
      ));
    };
  }
  page.addFailed = m_gameRuleFailed;
  const auto saveLimits = [this](const std::vector<std::string>& kept) {
    (void)m_config->setStateStringArray("games", "frame_limits", kept);
    if (m_gameLimitsChanged) {
      m_gameLimitsChanged();
    }
    requestContentRebuild();
  };
  page.setLimit = [stored, saveLimits](const std::string& appId, const std::string& limit) {
    auto kept = stored("frame_limits");
    saveLimits(limit.empty() ? game_tools::dropLimit(std::move(kept), appId) : game_tools::keepLimit(std::move(kept), appId, limit));
  };
  page.forget = [this, stored, saveLimits, changeRule](const std::string& appId) {
    (void)m_config->setStateStringArray("games", "played", game_tools::dropPlayed(stored("played"), appId));
    if (m_windowRules != nullptr && m_windowRules->ready()) {
      const WindowRuleSettings rule = m_windowRules->own(appId);
      if (rule.game == true || rule.tearing || rule.showFps) {
        changeRule(appId, [](WindowRuleSettings& kept) {
          if (kept.game == true) {
            kept.game.reset();
          }
          kept.tearing.reset();
          kept.showFps.reset();
        });
      }
    }
    saveLimits(game_tools::dropLimit(stored("frame_limits"), appId));
  };
  page.icon = [this, entries](const std::string& appId, float size) -> std::unique_ptr<Node> {
    if (const auto entry = app_identity::findDesktopEntry(appId, *entries)) {
      return appIcon(*entry, size);
    }
    // Steam names the icon of a game after its number.
    constexpr std::string_view kSteam = "steam_app_";
    return appId.starts_with(kSteam) ? appIcon(DesktopEntry{.icon = "steam_icon_" + appId.substr(kSteam.size())}, size) : nullptr;
  };
  page.parts = openParts();
  settings::addSettingsGames(*m_contentContainer, page);
}
