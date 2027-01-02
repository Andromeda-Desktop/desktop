#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "core/process/process.h"
#include "dbus/link/link_service.h"
#include "i18n/i18n.h"
#include "pipewire/pipewire_service.h"
#include "render/core/texture_manager.h"
#include "shell/settings/android_model.h"
#include "shell/settings/settings_alert.h"
#include "shell/settings/settings_content_android.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_window.h"
#include "system/desktop_entry_launch.h"
#include "app_catalog/desktop_entry.h"
#include "ui/builders.h"
#include "ui/controls/image.h"
#include "ui/dialogs/file_dialog.h"

#include <algorithm>
#include <filesystem>
#include <glib.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace page = settings::android_page;

namespace {
  constexpr std::uint16_t kPhoneIconPixels = 96;

  constexpr std::string_view kStore = "dev.andromeda.AppStore";

  const DesktopEntry* store() {
    const auto& entries = desktopEntries();
    const auto it = std::ranges::find(entries, kStore, &DesktopEntry::id);
    return it != entries.end() ? &*it : nullptr;
  }

  std::string text(const std::string& key) { return i18n::tr("settings.android." + key); }
} // namespace

bool SettingsWindow::androidShown() const {
  return isOpen() && m_searchQuery.empty() && (page::owns(m_detail) || (m_detail.empty() && pageHasPart("android")));
}

AndroidModel& SettingsWindow::androidModel() {
  if (m_android == nullptr) {
    m_android = std::make_unique<AndroidModel>(
        [this] {
          nameAndroidApp();
          if (androidShown()) {
            requestContentRebuild();
          }
        },
        [this] { return androidShown(); }, [this] { return m_linkProvider ? m_linkProvider() : nullptr; },
        m_sessionBus
    );
  }
  return *m_android;
}

void SettingsWindow::openAndroid(std::string_view package) {
  navigateTo("android");
  openDetail(page::mainDetail());
  if (!package.empty()) {
    const auto* app = androidModel().runner().find(package);
    openDetail(page::appDetail(app != nullptr ? *app : android::App{.package = std::string(package), .name = std::string(package)}));
  }
}

// A page opened by package before the apps were read has the package for its title until they are.
void SettingsWindow::nameAndroidApp() {
  const auto* app = androidModel().runner().find(page::packageOf(m_detail));
  if (app == nullptr || m_detail == page::appDetail(*app)) {
    return;
  }
  m_detail = page::appDetail(*app);
  if (!m_navHistory.empty()) {
    m_navHistory[m_navIndex].entry.detail = m_detail;
  }
  if (isOpen()) {
    requestSceneRebuild();
  }
}

settings::SettingsAndroidContext SettingsWindow::androidContext(float scale) {
  AndroidModel* model = &androidModel();
  const auto entries = desktopEntriesSnapshot();
  const auto remove = [this, model](const android::App& app) {
    const auto away = [this, model, package = app.package](bool keepFiles) {
      model->remove(package, keepFiles, [this] { (void)navigateUp(); });
    };
    settings::showSettingsAlert(
        m_modalHost,
        {.title = i18n::tr("settings.android.remove-title", "name", app.name),
         .body = text("remove-body"),
         .buttons =
             {{.text = i18n::tr("common.actions.cancel")},
              {.text = text("remove-keep"), .onClick = [away] { away(true); }},
              {.text = text("remove-all"),
               .variant = ButtonVariant::Destructive,
               .onClick = [away] { away(false); }}},
         .scale = uiScale()}
    );
  };
  const auto reset = [this, model] {
    const std::string package(page::packageOf(m_detail));
    showDeleteAlert(
        text(package.empty() ? "reset-title" : "reset-app-title"),
        text(package.empty() ? "reset-body" : "reset-app-body"), text("reset-do"),
        [model, package] { model->reset(package); }
    );
  };
  return {
      .scale = scale,
      .model = model,
      .detail = m_detail,
      .oneAlert = m_config->stateBool("android", "one_alert").value_or(true),
      .setOneAlert =
          [this](bool on) {
            (void)m_config->setStateBool("android", "one_alert", on);
            if (m_setOneAlert) {
              m_setOneAlert(on);
            }
            requestContentRebuild();
          },
      .openDetail = [this](std::string detail) { openDetail(std::move(detail)); },
      .openPage = [this](std::string name) { navigateTo(std::move(name)); },
      .appIcon = [this, entries](const std::string& id, float size) -> std::unique_ptr<Node> {
        for (const auto& entry : *entries) {
          if (entry.id == id || entry.id == id + ".desktop") {
            return appIcon(entry, size);
          }
        }
        return nullptr;
      },
      .phoneIcon = [this, model](const std::string& package, float size) -> std::unique_ptr<Node> {
        LinkService* link = m_linkProvider ? m_linkProvider() : nullptr;
        if (link == nullptr || !model->phone() || m_surface == nullptr) {
          return nullptr;
        }
        const auto picture = link->photoThumbnail(model->phone()->id, "/Apps/" + package, kPhoneIconPixels);
        if (picture == nullptr) {
          return nullptr;
        }
        Image* image = nullptr;
        auto node = ui::image({.out = &image, .fit = ImageFit::Contain, .width = size, .height = size});
        const bool loaded = image != nullptr
            && image->setSourceRaw(
                m_surface->renderTarget().renderer(), picture->data.data(), picture->data.size(), picture->width,
                picture->height, picture->rowStride, PixmapFormat::RGBA, true
            );
        return loaded ? std::move(node) : nullptr;
      },
      .recording =
          [this] {
            std::vector<std::pair<std::string, std::string>> out;
            if (const PipeWireService* audio = m_audioProvider ? m_audioProvider() : nullptr; audio != nullptr) {
              for (const PrivacyCapture& capture : audio->privacyState().captures) {
                if (capture.kind != PrivacyCaptureKind::Screen) {
                  out.emplace_back(
                      capture.appName, capture.kind == PrivacyCaptureKind::Camera ? "camera" : "microphone"
                  );
                }
              }
            }
            return out;
          }(),
      .chooseFile = [this] { chooseAndroidFile(); },
      .openLink = [] { LinkService::openApp(); },
      .openOrigins = store() == nullptr ? std::function<void()>{} : [this] {
        if (const DesktopEntry* entry = store(); entry != nullptr) {
          (void)desktop_entry_launch::launchAction(
              DesktopAction{.id = "origins"}, entry->name, entry->workingDir, false,
              {.activationToken = m_wayland->requestActivationToken(m_surface->wlSurface()),
               .dbusActivatable = true, .dbusAppId = std::string(kStore)}
          );
        }
      },
      .clearFiles =
          [this, model](const android::App& app) {
            showDeleteAlert(
                i18n::tr("settings.android.clear-title", "name", app.name), text("clear-body"), text("clear"),
                [model, package = app.package] { model->clearFiles(package); }
            );
          },
      .tellTrouble =
          [this](const android::App& app) {
            std::vector<settings::SettingsAlertButton> buttons{{.text = text("close")}};
            if (!app.trouble->log.empty()) {
              buttons.push_back({.text = text("trouble-record"), .onClick = [log = app.trouble->log] {
                                   (void)process::runAsync(std::vector<std::string>{"xdg-open", log});
                                 }});
            }
            settings::showSettingsAlert(
                m_modalHost,
                {.title = i18n::tr("settings.android.trouble-title", "name", app.name),
                 .body = app.trouble->why,
                 .buttons = std::move(buttons),
                 .scale = uiScale()}
            );
          },
      .appMenu =
          [this, remove, reset](const Node* button, const android::App& app) {
            enum : int { kReset, kRemove };
            openMenu(
                button, {{.id = kReset, .label = text("reset-app")}, {.id = kRemove, .label = text("remove")}},
                [remove, reset, app](int id) { id == kRemove ? remove(app) : reset(); }
            );
          },
      .reset = reset,
      .filter = m_androidFilter,
      .filterChanged = [this] { requestContentRebuild(); },
  };
}

void SettingsWindow::addAndroidContent(float scale) {
  if (m_buildPart != "android" || !page::owns(m_detail) || m_config == nullptr) {
    return;
  }
  androidModel().show();
  settings::addSettingsAndroid(*m_contentContainer, androidContext(scale));
}

void SettingsWindow::chooseAndroidFile() {
  const char* downloads = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
  (void)FileDialog::open(
      {.startDirectory = downloads != nullptr ? downloads : std::filesystem::path(g_get_home_dir()) / "Downloads",
       .extensions = {".apk", ".apkm", ".apks", ".xapk"},
       .title = text("install-file")},
      [this](const std::optional<std::filesystem::path>& chosen) {
        if (!chosen || !isOpen()) {
          return;
        }
        androidModel().inspect(*chosen, [this, file = *chosen](std::optional<android::Inspected> app) {
          if (!app || !isOpen()) {
            return;
          }
          settings::SettingsAlertRequest ask{
              .title = i18n::tr("settings.android.install-title", "name", app->label, "version", app->version),
              .buttons = {{.text = i18n::tr("common.actions.cancel")}},
              .scale = uiScale(),
          };
          if (app->refused) {
            ask.title = i18n::tr("settings.android.install-refused", "name", app->label);
            ask.buttons.front().text = text("close");
            ask.body = text(app->phoneOnly ? "install-phone-only" : "install-not-whole");
          } else {
            // Who made it matters more than that it is here already.
            ask.body = app->otherSigner ? text("install-other-signer")
                : app->unsignedFile     ? text("install-unsigned")
                : !app->installedVersion.empty()
                ? i18n::tr("settings.android.install-update", "version", app->installedVersion)
                : text("install-body-" + androidModel().runner().every.firstAnswer);
            ask.buttons.push_back(
                {.text = text("install"),
                 .variant = ButtonVariant::Primary,
                 .onClick =
                     [this, file, app = *app] {
                       androidModel().install({file}, app);
                       requestContentRebuild();
                     }}
            );
            ask.defaultIndex = app->otherSigner || app->unsignedFile ? 0 : 1;
          }
          settings::showSettingsAlert(m_modalHost, std::move(ask));
        });
      }
  );
}
