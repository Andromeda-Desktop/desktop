#include "auth/biometric_enrollment.h"
#include "auth/password_changer.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/process/process.h"
#include "core/shared_worker.h"
#include "dbus/system_interactive_call.h"
#include "i18n/i18n.h"
#include "lockscreen/lockscreen_settings.h"
#include "security/secret_store.h"
#include "shell/settings/settings_alert.h"
#include "shell/settings/settings_content_privacy.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_window.h"
#include "system/location_service.h"
#include "system/app_permissions.h"
#include "app_catalog/desktop_entry.h"
#include "ui/dialogs/file_dialog.h"
#include "util/parse_number.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <pwd.h>
#include <sstream>
#include <string_view>
#include <systemd/sd-bus.h>
#include <unistd.h>
#include <vector>

namespace gs = settings::global_shortcuts;

namespace {

  template <class... F> struct Overload : F... {
    using F::operator()...;
  };

  const DesktopEntry* findAppEntry(const std::vector<DesktopEntry>& entries, const std::string& app) {
    const auto found = std::ranges::find_if(entries, [&](const DesktopEntry& entry) {
      return entry.id == app || entry.id == app + ".desktop";
    });
    return found != entries.end() ? &*found : nullptr;
  }

  std::string appEntryName(const std::string& app) {
    const auto entries = desktopEntriesSnapshot();
    const DesktopEntry* entry = findAppEntry(*entries, app);
    return entry != nullptr && !entry->name.empty() ? entry->name : app;
  }

  constexpr auto kBiometricsAction = "org.andromeda.biometrics.manage";
  constexpr auto kFaceAdminHelper = "/usr/lib/andromeda/andromeda-face-admin";
  constexpr auto kFingerAdminHelper = "/usr/lib/andromeda/andromeda-finger-admin";

  // The admin-prompt stacks the andromeda-{face,finger}-admin helpers edit; polkit-1 falls back to the vendor copy,
  // which is the stack in effect until the finger helper copies it to /etc.
  enum class PamLine : std::uint8_t { Missing, Off, On };
  PamLine pamLineState(const char* path, std::string_view module) {
    std::ifstream file(path);
    PamLine state = PamLine::Missing;
    for (std::string line; std::getline(file, line);) {
      if (line.find(module) == std::string::npos || line.find("sufficient") == std::string::npos) {
        continue;
      }
      if (line.starts_with("auth")) {
        return PamLine::On;
      }
      if (line.starts_with("#andromeda-off ")) {
        state = PamLine::Off;
      }
    }
    return state;
  }

  std::vector<PamLine> adminStacks(std::string_view module) {
    std::vector<PamLine> states;
    const bool etcPolkit = ::access("/etc/pam.d/polkit-1", F_OK) == 0;
    for (const char* path : {"/etc/pam.d/sudo", etcPolkit ? "/etc/pam.d/polkit-1" : "/usr/lib/pam.d/polkit-1"}) {
      if (::access(path, F_OK) == 0) {
        states.push_back(pamLineState(path, module));
      }
    }
    return states;
  }

  // nullopt: no stack has a pam_gaze line (gaze is not installed); true: every stack with one has it active.
  std::optional<bool> faceAdminState() {
    const auto states = adminStacks("pam_gaze.so");
    if (std::ranges::all_of(states, [](PamLine s) { return s == PamLine::Missing; })) {
      return std::nullopt;
    }
    return std::ranges::none_of(states, [](PamLine s) { return s == PamLine::Off; });
  }

  // On when the shared stack every login includes has pam_fprintd (Debian's pam-auth-update), or when every admin
  // stack has an active line: the helper's "on" adds it to each.
  bool fingerAdminState() {
    for (const char* path : {"/etc/pam.d/common-auth", "/etc/pam.d/system-auth"}) {
      std::ifstream file(path);
      for (std::string line; std::getline(file, line);) {
        if (line.starts_with("auth") && line.find("pam_fprintd.so") != std::string::npos) {
          return true;
        }
      }
    }
    const auto states = adminStacks("pam_fprintd.so");
    return !states.empty() && std::ranges::all_of(states, [](PamLine s) { return s == PamLine::On; });
  }

  std::string currentUser() {
    const passwd* pw = getpwuid(getuid());
    return pw != nullptr && pw->pw_name != nullptr ? pw->pw_name : "";
  }

  // Field 22 of /proc/self/stat: polkit pairs it with the pid so a reused pid is not trusted.
  std::uint64_t processStartTime() {
    std::ifstream file("/proc/self/stat");
    std::string stat((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const auto close = stat.rfind(')');
    if (close == std::string::npos) {
      return 0;
    }
    std::istringstream fields(stat.substr(close + 2));
    std::string field;
    // After ")" the fields start at 3 (state); start-time is field 22.
    for (int i = 3; i <= 22 && (fields >> field); ++i) {
    }
    return parseNumber<std::uint64_t>(field).value_or(0);
  }

} // namespace

namespace {

  // fprintd's own enroll and delete action: Ubuntu's fprintd asks for it (auth_self_keep), some distros allow it.
  constexpr auto kFprintEnrollAction = "net.reactivated.fprint.device.enroll";

  struct PolkitAnswer {
    bool authorized = false;
    // Not authorized yet, but would be after the user authenticates.
    bool challenge = false;
    std::string error;
  };

  // polkit CheckAuthorization for this process; `interactive` lets polkit show its password dialog.
  void checkAuthorization(
      SystemBus& bus, const char* action, bool interactive, std::function<void(PolkitAnswer)> done
  ) {
    dbus::callInteractive(
        bus, "org.freedesktop.PolicyKit1", "/org/freedesktop/PolicyKit1/Authority",
        "org.freedesktop.PolicyKit1.Authority", "CheckAuthorization",
        [action, interactive](sd_bus_message* m) {
          return sd_bus_message_append(
              m, "(sa{sv})sa{ss}us", "unix-process", 2, "pid", "u", static_cast<std::uint32_t>(getpid()),
              "start-time", "t", static_cast<std::uint64_t>(processStartTime()), action, 0,
              static_cast<std::uint32_t>(interactive ? 1 : 0), ""
          );
        },
        [done = std::move(done)](sd_bus_message* result, std::string error) {
          PolkitAnswer answer{.error = std::move(error)};
          if (result != nullptr && sd_bus_message_enter_container(result, 'r', "bba{ss}") >= 0) {
            int authorized = 0;
            int challenge = 0;
            if (sd_bus_message_read(result, "bb", &authorized, &challenge) >= 0) {
              answer.authorized = authorized != 0;
              answer.challenge = challenge != 0;
            }
          }
          done(std::move(answer));
        }
    );
  }

} // namespace

// One password prompt per change. When fprintd asks for its own action, Settings asks for that one: polkit keeps the
// grant for this process, so fprintd's own check passes without a second prompt. When fprintd allows the change
// without a password, Settings still asks for org.andromeda.biometrics.manage.
void SettingsWindow::authorizeBiometrics(
    std::function<void()> then, std::optional<LatestRequest::Ticket> enrollTicket
) {
  if (m_systemBus == nullptr) {
    return;
  }
  const std::weak_ptr<void> alive = m_aliveGuard;
  auto finish = [this, alive, enrollTicket, then = std::move(then)](PolkitAnswer answer) {
    if (alive.expired() || (enrollTicket.has_value() && !m_enrollAuth.current(*enrollTicket))) {
      return;
    }
    if (!answer.authorized) {
      m_privacyStatus = answer.error.empty() ? i18n::tr("settings.privacy.not-allowed") : answer.error;
      if (m_enrollSheet != nullptr) {
        m_enrollSheet->close();
      }
      if (isOpen()) {
        requestContentRebuild();
      }
      return;
    }
    then();
  };
  checkAuthorization(
      *m_systemBus, kFprintEnrollAction, /*interactive=*/false,
      [this, alive, finish = std::move(finish)](PolkitAnswer fprint) mutable {
        if (alive.expired() || m_systemBus == nullptr) {
          return;
        }
        const char* action = fprint.challenge ? kFprintEnrollAction : kBiometricsAction;
        checkAuthorization(*m_systemBus, action, /*interactive=*/true, std::move(finish));
      }
  );
}

// passwd runs on SharedWorker: a wrong password holds it for the pam_faillock delay (about 2 s), a stalled PAM
// stack up to a minute (password_changer.h).
void SettingsWindow::changePassword() {
  settings::PasswordDraft& draft = m_passwordDraft;
  if (draft.busy) {
    return;
  }
  const auto refuse = [this, &draft](const char* key) {
    draft.status = i18n::tr(key);
    draft.statusError = true;
    requestContentRebuild();
  };
  if (draft.current.empty() || draft.next.empty()) {
    refuse("settings.privacy.password-empty");
    return;
  }
  if (draft.next != draft.verify) {
    refuse("settings.privacy.password-mismatch");
    return;
  }
  draft.busy = true;
  draft.status.clear();
  requestContentRebuild();
  SharedWorker::instance().post<password_change::Result>(
      m_aliveGuard,
      [current = draft.current, next = draft.next]() mutable {
        return password_change::change(current, next, security::changeLoginKeyringPassword);
      },
      [this](password_change::Result result) {
        settings::PasswordDraft& d = m_passwordDraft;
        d.busy = false;
        d.statusError = !result.ok;
        if (result.ok) {
          d.status = i18n::tr(result.keyringFailed ? "settings.privacy.password-changed-keyring"
                                                   : "settings.privacy.password-changed");
        } else if (result.wrongCurrent) {
          d.status = i18n::tr("settings.privacy.password-wrong");
        } else {
          d.status = result.message.empty() ? i18n::tr("settings.privacy.change-failed") : result.message;
        }
        for (std::string* field : {&d.current, &d.next, &d.verify}) {
          std::fill(field->begin(), field->end(), '\0');
          field->clear();
        }
        if (isOpen()) {
          requestContentRebuild();
        }
      }
  );
}

void SettingsWindow::loadAppAccess() {
  static constexpr std::pair<const char*, const char*> kMeta[] = {
      {"settings.privacy.camera", "camera"},           {"settings.privacy.location", "map-pin"},
      {"settings.privacy.screenshots", "screenshot"},  {"settings.privacy.screen-sharing", "screen-share"},
      {"settings.privacy.remote-control", "device-desktop-cog"},
  };
  const auto& kinds = AppPermissions::kinds();
  if (m_access.empty()) {
    for (std::size_t i = 0; i < kinds.size(); ++i) {
      m_access.push_back({.table = kinds[i].table, .titleKey = kMeta[i].first, .glyph = kMeta[i].second,
                          .tokens = kinds[i].id.empty()});
    }
  }
  for (std::size_t i = 0; i < kinds.size(); ++i) {
    m_permissions->load(kinds[i], [this, i](AppPermissions::Grants grants) {
      auto& view = m_access[i];
      view.loaded = true;
      view.apps.clear();
      for (const auto& grant : grants) {
        view.apps.push_back({.id = grant.app,
                             .label = grant.app.empty() ? i18n::tr("settings.privacy.host-apps") : grant.app,
                             .allowed = grant.allowed});
      }
      if (isOpen() && pageHasPart("privacy")) {
        requestContentRebuild();
      }
    });
  }
}

void SettingsWindow::ensureEnrollment() {
  if (m_enroll != nullptr || m_systemBus == nullptr) {
    return;
  }
  m_enroll = std::make_unique<BiometricEnrollment>(m_systemBus, currentUser());
  m_enroll->setChangedCallback([this] {
    if (!isOpen()) {
      return;
    }
    if (m_enrollSheet != nullptr) {
      m_enrollSheet->sync(*m_enroll);
    }
    // A sensor found or lost changes which Lock Screen rows exist.
    const std::pair present{m_enroll->facePresent(), m_enroll->fingerPresent()};
    const bool presenceChanged = std::exchange(m_biometricPresence, present) != present;
    if (presenceChanged) {
      requestContentRebuild(/*refreshRegistry=*/true, /*refreshFilterRow=*/true);
    } else if (pageHasPart("sign-in")) {
      requestContentRebuild();
    }
  });
  m_enroll->setFinishedCallback([this](BiometricEnrollment::Method /*method*/, bool ok) {
    // The sheet shows the outcome; the page notes a failure only when the sheet is gone.
    if (m_enrollSheet != nullptr && m_enrollSheet->isOpen()) {
      m_enrollSheet->finished(ok, m_enroll->failure());
      return;
    }
    m_privacyStatus = ok ? std::string{} : i18n::tr("settings.privacy.enroll-failed");
  });
  m_enroll->probe();
}

bool SettingsWindow::openEnrollSheet(bool face, float scale) {
  if (m_enroll == nullptr || m_wayland == nullptr || m_renderContext == nullptr || m_surface == nullptr
      || m_config == nullptr) {
    return false;
  }
  // A fingerprint sheet opens after a polkit prompt, so other overlays may have opened since the Add press.
  if (m_widgetAddPopup != nullptr && m_widgetAddPopup->isOpen()) {
    m_widgetAddPopup->close();
  }
  if (m_searchPickerPopup != nullptr && m_searchPickerPopup->isOpen()) {
    m_searchPickerPopup->close();
  }
  dismissOpenSelectDropdown();
  if (m_enrollSheet == nullptr) {
    m_enrollSheet = std::make_unique<settings::BiometricEnrollSheet>();
    m_enrollSheet->initialize(*m_wayland, *m_config, *m_renderContext);
  }
  const auto method = face ? BiometricEnrollment::Method::Face : BiometricEnrollment::Method::Finger;
  m_enrollSheet->open(settings::BiometricEnrollSheetRequest{
      .parent =
          PopupParent{
              .surface = m_surface.get(),
              .output = m_wayland->outputId(m_output),
              .serial = m_wayland->lastInputSerial(),
              .width = m_surface->width(),
              .height = m_surface->height(),
          },
      .face = face,
      .scale = scale,
      // No rebuild: the page does not show the enrollment, and leavePrivacy closes the sheet mid-rebuild.
      .cancel =
          [this] {
            m_enrollAuth.cancel();
            if (m_enroll != nullptr) {
              m_enroll->stop();
            }
          },
      .retry =
          [this, method] {
            if (method == BiometricEnrollment::Method::Face) {
              m_enroll->start(method);
            } else {
              authorizeBiometrics([this, method] { m_enroll->start(method); }, m_enrollAuth.begin());
            }
          },
  });
  return m_enrollSheet->isOpen();
}

void SettingsWindow::ensureSensors() {
  if (m_sensors != nullptr || m_systemBus == nullptr) {
    return;
  }
  // A found sensor adds its rows: automatic brightness, adaptive white point, presence.
  m_sensors = std::make_unique<SensorAvailability>(*m_systemBus, [this] {
    if (isOpen()) {
      requestContentRebuild(/*refreshRegistry=*/true, /*refreshFilterRow=*/true);
    }
  });
}

void SettingsWindow::leaveGlobalShortcuts() {
  for (const gs::Action& action : m_globalShortcuts.handle(gs::Leave{})) {
    if (std::holds_alternative<gs::CancelCapture>(action) && m_compositorSettings != nullptr) {
      m_compositorSettings->cancelCapture();
    }
  }
}

void SettingsWindow::leavePrivacy() {
  // Runs on every rebuild of another page, so it must not request a rebuild itself.
  leaveGlobalShortcuts();
  m_trustedApps.load = settings::TrustedAppsView::Load::NotLoaded;
}

void SettingsWindow::leaveSignIn() {
  m_enrollAuth.cancel();
  if (m_enrollSheet != nullptr) {
    m_enrollSheet->close();
  }
  if (m_enroll != nullptr && m_enroll->enrolling() != BiometricEnrollment::Method::None) {
    m_enroll->stop();
  }
  if (!m_passwordDraft.busy) {
    for (std::string* field : {&m_passwordDraft.current, &m_passwordDraft.next, &m_passwordDraft.verify}) {
      std::fill(field->begin(), field->end(), '\0');
      field->clear();
    }
    m_passwordDraft.status.clear();
  }
}

void SettingsWindow::addPrivacyContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  // "sign-in" (password, face, fingerprint) and "privacy" (what apps may use) are parts of two pages.
  const bool signIn = m_buildPart == "sign-in";
  if ((!signIn && m_buildPart != "privacy") || (!m_detail.empty() && !m_detail.starts_with("privacy:"))) {
    return;
  }
  if (signIn) {
    ensureEnrollment();
  } else {
    if (m_permissions == nullptr && m_sessionBus != nullptr) {
      m_permissions = std::make_unique<AppPermissions>(*m_sessionBus);
    }
    // The Services page creates m_permissions too, without the access tables: their own state says whether they loaded.
    if (m_permissions != nullptr && m_access.empty()) {
      loadAppAccess();
    }
    if (m_globalShortcuts.load == gs::Load::Loading) {
      (void)m_globalShortcuts.handle(gs::Loaded{.apps = fetchGlobalShortcuts()});
    }
    if (m_trustedApps.load == settings::TrustedAppsView::Load::NotLoaded) {
      loadTrustedApps();
    }
  }
  const auto& lock = lockscreenSettings(m_config->config());
  // A 250-byte root-readable file in /etc: no disk wait worth a worker.
  const std::optional<bool> faceAdmin = faceAdminState();
  BiometricEnrollment* enroll = m_enroll.get();
  const auto done = [this](bool ok) {
    m_privacyStatus = ok ? std::string{} : i18n::tr("settings.privacy.change-failed");
    if (isOpen()) {
      requestContentRebuild();
    }
  };
  const auto confirmRemove = [this, scale](std::string name, std::function<void()> remove) {
    settings::showSettingsAlert(
        m_modalHost,
        settings::SettingsAlertRequest{
            .title = i18n::tr("settings.privacy.remove-confirm", "name", name),
            .buttons = {
                {.text = i18n::tr("common.actions.cancel")},
                {.text = i18n::tr("settings.privacy.remove"),
                 .variant = ButtonVariant::Destructive,
                 .onClick = std::move(remove)},
            },
            // Cancel is the default for a destructive action, so Enter never removes.
            .defaultIndex = 0,
            .scale = scale,
        }
    );
  };
  settings::SettingsControlFactory factory(contentContext());
  std::string foundCity;
  bool locationFailed = false;
  if (const LocationService* location = m_locationProvider ? m_locationProvider() : nullptr; location != nullptr) {
    if (const auto resolved = location->resolvedLocation()) {
      foundCity = resolved->name;
    }
    locationFailed = !location->error().empty();
  }
  settings::addSettingsPrivacy(
      *m_contentContainer,
      settings::SettingsPrivacyContext{
          .scale = scale,
          .signIn = signIn,
          .rows = shownRows(),
          .factory = &factory,
          .detail = m_detail,
          .biometricsKnown = enroll != nullptr,
          .facePresent = enroll != nullptr && enroll->facePresent(),
          .fingerPresent = enroll != nullptr && enroll->fingerPresent(),
          .fprintdMissing = enroll != nullptr && enroll->fprintdMissing(),
          .faces = enroll != nullptr ? enroll->faces() : std::vector<std::string>{},
          .fingers = enroll != nullptr ? enroll->fingers() : std::vector<std::string>{},
          .status = m_privacyStatus,
          .faceUnlock = lock.face,
          .faceOnRequest = lock.faceOnRequest,
          .fingerprintUnlock = lock.fingerprint,
          .faceAdminKnown = faceAdmin.has_value() && ::access(kFaceAdminHelper, X_OK) == 0,
          .faceAdmin = faceAdmin.value_or(false),
          .setFaceAdmin =
              [this](bool on) {
                const bool started = process::runAsync(
                    std::vector<std::string>{"pkexec", kFaceAdminHelper, on ? "on" : "off"},
                    process::RunCallbacks{
                        .onExit =
                            [this, alive = std::weak_ptr<void>(m_aliveGuard)](const process::RunResult& result) {
                              // Runs on the process worker thread: the status and the rebuild belong to the main loop.
                              DeferredCall::callLater([this, alive, ok = static_cast<bool>(result)] {
                                if (alive.expired()) {
                                  return;
                                }
                                m_privacyStatus = ok ? std::string{} : i18n::tr("settings.privacy.change-failed");
                                if (isOpen()) {
                                  requestContentRebuild();
                                }
                              });
                            },
                    }
                );
                if (!started) {
                  m_privacyStatus = i18n::tr("settings.privacy.change-failed");
                  requestContentRebuild();
                }
              },
          .fingerAdminKnown = ::access(kFingerAdminHelper, X_OK) == 0,
          .fingerAdmin = fingerAdminState(),
          .setFingerAdmin =
              [this](bool on) {
                const bool started = process::runAsync(
                    std::vector<std::string>{"pkexec", kFingerAdminHelper, on ? "on" : "off"},
                    process::RunCallbacks{
                        .onExit =
                            [this, alive = std::weak_ptr<void>(m_aliveGuard)](const process::RunResult& result) {
                              // Runs on the process worker thread: the status and the rebuild belong to the main loop.
                              DeferredCall::callLater([this, alive, ok = static_cast<bool>(result)] {
                                if (alive.expired()) {
                                  return;
                                }
                                m_privacyStatus = ok ? std::string{} : i18n::tr("settings.privacy.change-failed");
                                if (isOpen()) {
                                  requestContentRebuild();
                                }
                              });
                            },
                    }
                );
                if (!started) {
                  m_privacyStatus = i18n::tr("settings.privacy.change-failed");
                  requestContentRebuild();
                }
              },
          .openDetail =
              [this](std::string detail) {
                m_privacyStatus.clear();
                openDetail(std::move(detail));
              },
          .back =
              [this] {
                m_privacyStatus.clear();
                leavePrivacy();
                leaveSignIn();
                leaveDetail();
              },
          .setBool = [this](std::vector<std::string> path, bool value) { setSettingOverride(std::move(path), value); },
          // gazed asks polkit itself (com.gundulabs.gaze.manage-faces) before it stores a face.
          .addFace =
              [this, enroll, scale] {
                m_privacyStatus.clear();
                m_enrollAuth.cancel();
                if (openEnrollSheet(/*face=*/true, scale)) {
                  enroll->start(BiometricEnrollment::Method::Face);
                }
              },
          .addFinger =
              [this, enroll, scale] {
                m_privacyStatus.clear();
                authorizeBiometrics(
                    [this, enroll, scale] {
                      if (openEnrollSheet(/*face=*/false, scale)) {
                        enroll->start(BiometricEnrollment::Method::Finger);
                      }
                    },
                    m_enrollAuth.begin()
                );
              },
          .removeFace = [enroll, done, confirmRemove](
                            std::string name
                        ) { confirmRemove(name, [enroll, done, name] { enroll->removeFace(name, done); }); },
          .renameFace =
              [this, enroll, done](std::string from, std::string to) {
                enroll->renameFace(from, to, [this, done](bool ok) {
                  done(ok);
                  if (ok && m_detail.ends_with("\trename")) {
                    leaveDetail();
                  }
                });
              },
          .removeFinger =
              [this, enroll, done, confirmRemove](std::string finger) {
                confirmRemove(BiometricEnrollment::fingerLabel(finger), [this, enroll, done, finger] {
                  authorizeBiometrics([enroll, done, finger] { enroll->removeFinger(finger, done); });
                });
              },
          .password = &m_passwordDraft,
          .access = m_access,
          .setAccess =
              [this](std::string table, std::string app, bool allowed) {
                const auto& kinds = AppPermissions::kinds();
                const auto kind = std::ranges::find(kinds, table, &AppPermissions::Kind::table);
                if (kind == kinds.end() || m_permissions == nullptr) {
                  return;
                }
                // The grant's store entries come from a fresh load: the view keeps only what the rows show.
                m_permissions->load(*kind, [this, kind = *kind, app, allowed](AppPermissions::Grants grants) {
                  const auto grant = std::ranges::find(grants, app, &AppPermissions::Grant::app);
                  if (grant == grants.end()) {
                    loadAppAccess();
                    return;
                  }
                  m_permissions->setAllowed(kind, *grant, allowed, [this](bool ok) {
                    m_privacyStatus = ok ? std::string{} : i18n::tr("settings.privacy.change-failed");
                    loadAppAccess();
                  });
                });
              },
          .shortcuts = &m_globalShortcuts,
          .shortcutEvent = [this, scale](gs::Event event) { globalShortcutsEvent(std::move(event), scale); },
          .toggledShortcutApps = &m_toggledShortcutApps,
          .toggleShortcutApp =
              [this](std::string app) {
                if (!m_toggledShortcutApps.erase(app)) {
                  m_toggledShortcutApps.insert(std::move(app));
                }
                requestContentRebuild();
              },
          .appName = [](const std::string& app) { return appEntryName(app); },
          .appIcon = [this](const std::string& app, float size) -> std::unique_ptr<Node> {
            const auto entries = desktopEntriesSnapshot();
            const DesktopEntry* entry = findAppEntry(*entries, app);
            return entry != nullptr ? appIcon(*entry, size) : nullptr;
          },
          .trustedApps = &m_trustedApps,
          .addTrustedApp = [this] { addTrustedApp(); },
          .removeTrustedApp = [this](std::string path) { removeTrustedApp(path); },
          .openKeyboardShortcuts = [this] { navigateTo("shortcuts"); },
          .changePassword = [this] { changePassword(); },
          .foundCity = std::move(foundCity),
          .locationFailed = locationFailed,
          .openScreenTime = m_openScreenTime,
          .openSignIn = [this] { navigateTo("sign-in"); },
      }
  );
}

void SettingsWindow::globalShortcutsEvent(gs::Event event, float scale) {
  const bool wasConfirm = std::holds_alternative<gs::Confirm>(m_globalShortcuts.edit);
  for (gs::Action& action : m_globalShortcuts.handle(std::move(event))) {
    std::visit(
        Overload{
            [this, scale](gs::Capture&) {
              if (m_compositorSettings == nullptr) {
                globalShortcutsEvent(gs::Captured{.chord = {}}, scale);
                return;
              }
              m_compositorSettings->captureChord([this, scale](std::string chord) {
                globalShortcutsEvent(gs::Captured{.chord = std::move(chord)}, scale);
              });
            },
            [this](gs::CancelCapture&) {
              if (m_compositorSettings != nullptr) {
                m_compositorSettings->cancelCapture();
              }
            },
            [this, scale](gs::Assign& assign) {
              const std::string arg =
                  assign.app + " " + assign.id + " " + (assign.chord.empty() ? std::string("off") : assign.chord);
              const auto reply = m_platform == nullptr
                                     ? std::nullopt
                                     : m_platform->andromedaRuntime().requestCommand("global-shortcuts-assign", arg);
              gs::Assigned result{.result = gs::Assigned::Result::Failed, .holder = {}};
              if (reply.has_value()) {
                const nlohmann::json& ok = (*reply)["ok"];
                const std::string reason = ok.value("reason", "");
                result.result = ok.value("assigned", false) ? gs::Assigned::Result::Ok
                                : reason == "in_use"        ? gs::Assigned::Result::InUse
                                                            : gs::Assigned::Result::Reserved;
                result.holder = ok.value("holder", "");
              }
              globalShortcutsEvent(std::move(result), scale);
            },
            [this, scale](gs::Revoke& revoke) {
              const bool ok = m_platform != nullptr
                              && m_platform->andromedaRuntime()
                                     .requestCommand("global-shortcuts-revoke", revoke.app.empty() ? "all" : revoke.app)
                                     .has_value();
              globalShortcutsEvent(gs::Removed{.ok = ok}, scale);
            },
            [this, scale](gs::Reload&) { globalShortcutsEvent(gs::Loaded{.apps = fetchGlobalShortcuts()}, scale); },
        },
        action
    );
  }
  if (const auto* confirm = std::get_if<gs::Confirm>(&m_globalShortcuts.edit); confirm != nullptr && !wasConfirm) {
    const bool all = confirm->app.empty();
    const std::string name = all ? std::string{} : appEntryName(confirm->app);
    const auto answer = [this, scale](bool remove) { globalShortcutsEvent(gs::Answer{.remove = remove}, scale); };
    settings::showSettingsAlert(
        m_modalHost,
        settings::SettingsAlertRequest{
            .title = all ? i18n::tr("settings.privacy.shortcuts-remove-all-title")
                         : i18n::tr("settings.privacy.shortcuts-remove-title", "app", name),
            .body = all ? i18n::tr("settings.privacy.shortcuts-remove-all-body", "count",
                                   std::to_string(m_globalShortcuts.apps.size()))
                        : i18n::tr("settings.privacy.shortcuts-remove-body", "app", name),
            .buttons = {
                {.text = i18n::tr("common.actions.cancel"), .onClick = [answer] { answer(false); }},
                {.text = i18n::tr(all ? "settings.privacy.shortcuts-remove-all-button" : "settings.privacy.remove"),
                 .variant = ButtonVariant::Destructive,
                 .onClick = [answer] { answer(true); }},
            },
            // Cancel is the default for a destructive action, so Enter never removes.
            .defaultIndex = 0,
            .scale = scale,
            .onDismissed = [answer] { answer(false); },
        }
    );
  }
  if (isOpen()) {
    requestContentRebuild();
  }
}

std::optional<std::vector<gs::App>> SettingsWindow::fetchGlobalShortcuts() const {
  if (m_platform == nullptr) {
    return std::nullopt;
  }
  const auto reply = m_platform->andromedaRuntime().requestCommand("global-shortcuts");
  return reply.has_value() ? gs::parseApps((*reply)["ok"]) : std::nullopt;
}

void SettingsWindow::loadTrustedApps() {
  using Load = settings::TrustedAppsView::Load;
  const auto reply = m_platform == nullptr ? std::unexpected(std::string{})
                                           : m_platform->andromedaRuntime().commandResult("trusted-binaries");
  m_trustedApps.paths.clear();
  if (!reply.has_value() || !reply->is_array()) {
    m_trustedApps.load = Load::Unavailable;
    return;
  }
  for (const auto& path : *reply) {
    if (path.is_string()) {
      m_trustedApps.paths.push_back(path.get<std::string>());
    }
  }
  m_trustedApps.load = Load::Ready;
}

void SettingsWindow::addTrustedApp() {
  FileDialogOptions options;
  options.title = i18n::tr("settings.privacy.screen-input-add-title");
  options.startDirectory = "/usr/bin";
  const bool opened = FileDialog::open(std::move(options), [this](std::optional<std::filesystem::path> result) {
    if (!result.has_value() || m_platform == nullptr) {
      return;
    }
    const auto added = m_platform->andromedaRuntime().commandResult("trusted-binary-add", result->native());
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 5> kErrors{{
        {"not-executable", "settings.privacy.screen-input-not-app"},
        {"script", "settings.privacy.screen-input-script"},
        {"runs-other-code", "settings.privacy.screen-input-runner"},
        {"too-many", "settings.privacy.screen-input-too-many"},
        {"too-long", "settings.privacy.screen-input-not-app"},
    }};
    m_privacyStatus.clear();
    if (!added.has_value()) {
      const auto it = std::ranges::find(kErrors, std::string_view(added.error()), &std::pair<std::string_view, std::string_view>::first);
      m_privacyStatus = i18n::tr(it != kErrors.end() ? it->second : "settings.privacy.change-failed");
    }
    loadTrustedApps();
    requestContentRebuild();
  });
  if (!opened) {
    m_privacyStatus = i18n::tr("settings.privacy.change-failed");
    requestContentRebuild();
  }
}

void SettingsWindow::removeTrustedApp(const std::string& path) {
  const bool ok = m_platform != nullptr
                  && m_platform->andromedaRuntime().commandResult("trusted-binary-remove", path).has_value();
  m_privacyStatus = ok ? std::string{} : i18n::tr("settings.privacy.change-failed");
  loadTrustedApps();
  requestContentRebuild();
}

void SettingsWindow::onLocationChanged() {
  if (isOpen() && pageHasPart("privacy") && m_detail.empty() && m_searchQuery.empty()) {
    requestContentRebuild();
  }
}
