#include "shell/settings/settings_places.h"

#include "i18n/i18n.h"
#include "shell/settings/android_model.h"
#include "shell/settings/settings_pages.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace settings {
  namespace {

    constexpr std::string_view kIdPrefix = "place:";

    // Roughly the first screen's order; rows stand in the order their part draws them.
    constexpr auto kPlaces = std::to_array<SettingsPlace>({
        {"wifi", {}, "wifi wireless wlan internet"},
        {"wifi", "settings.wifi.nearby", "saved known forget password join"},
        {"bluetooth", {}, "wireless headphones"},
        {"bluetooth", "settings.bluetooth.mine", "pair paired connect headphones keyboard mouse"},
        {"network", {}, "internet connection lan"},
        {"network", "settings.network.ethernet", "cable wired lan"},
        {"network", "settings.network.cellular", "sim mobile lte 5g"},
        {"network", "settings.network.vpn", "wireguard openvpn tunnel"},
        {"network", "settings.proxy.title", "pac socks http setup file"},
        {"network", "settings.wifi.ip-address", "ip dns address"},
        {"appearance", {}, "theme look style"},
        {"wallpaper", {}, "background picture"},
        {"lock-screen", {}, "lock password greeting"},
        {"lock-screen", "settings.users.login-screen", "greeter login display manager gdm sddm switch"},
        {"desktop-layout", {}, "preset style macos mac windows"},
        {"bar", {}, "panel top bar taskbar widgets tray"},
        {"desktop-dock", {}, "taskbar panel icons"},
        {"notifications", {}, "alerts pop-ups focus do not disturb"},
        {"displays", {}, "monitor screen"},
        {"displays", "settings.displays.size", "scale scaling zoom dpi bigger larger"},
        {"displays", "settings.displays.resolution", "pixels 1080p 1440p 4k"},
        {"displays", "settings.displays.refresh-rate", "hz hertz fps"},
        {"displays", "settings.displays.brightness", "dim bright backlight"},
        {"displays", "settings.displays.rotation",
         "rotate rotation turn portrait landscape orientation automatic tablet 2-in-1"},
        {"displays", "settings.displays.color-profile", "icc icm calibration color management wide gamut"},
        {"displays", "settings.displays.multiple", "mirror duplicate extend projector second screen"},
        {"displays", "settings.displays.lid-close", "laptop external"},
        {"displays", "settings.displays.lid-keep-awake", "laptop sleep clamshell"},
        {"displays", "settings.displays.vrr", "adaptive sync freesync g-sync vrr games"},
        {"displays", "settings.displays.hdr", "high dynamic range"},
        {"displays", "settings.displays.tearing", "games vsync latency"},
        {"displays", "settings.displays.workspace-count", "number of workspaces virtual desktops spaces"},
        {"displays", "settings.displays.workspace-axis", "virtual desktops horizontal vertical"},
        {"displays", "settings.displays.cyclic-workspaces", "virtual desktops loop"},
        {"agents", {}, "ai assistant claude codex mcp automation computer use"},
        {"agents", "settings.agents-page.may-ask", "ai allow permission access"},
        {"agents", "settings.agents-page.locked", "ai lock screen"},
        {"agents", "settings.agents-page.without-asking", "ai remember trusted permission"},
        {"agents", "settings.agents-page.history", "ai log what did activity"},
        {"agents", "settings.agents-page.connect", "ai mcp command claude codex"},
        {"games", {}, "gaming steam fps performance"},
        {"games", "settings.games-page.feel", "tearing vsync smooth fast cool latency fps frame limit"},
        {"games", "settings.games-page.in-bar", "stats fps frame rate temperature"},
        {"games", "settings.games-page.tools", "overlay super g frame rate screenshot"},
        {"games", "settings.games-page.yours", "fps cap frame limit"},
        {"sound", {}, "audio volume"},
        {"sound", "settings.sound.output", "audio speakers headphones hdmi"},
        {"sound", "settings.sound.output-volume", "audio loudness louder output"},
        {"sound", "settings.sound.input", "audio microphone mic"},
        {"sound", "settings.sound.input-volume", "audio microphone mic gain"},
        {"sound", "settings.sound.apps", "audio volume mixer per app"},
        {"sound", "settings.sound.enhance-speakers", "audio bass equalizer tuning"},
        {"sound", "settings.sound.style", "audio equalizer music movie voice"},
        {"power", {}, "energy charge"},
        {"power", "settings.power-page.mode", "performance balanced saver profile"},
        {"power", "settings.power-page.limit", "battery charge 80"},
        {"power", "settings.power-page.lid-battery", "laptop close sleep"},
        {"power", "settings.power-page.lid-power", "laptop close sleep plugged in"},
        {"power", "settings.power-page.lid-docked", "laptop close external monitor"},
        {"power", "settings.power-page.power-button", "press shut down"},
        {"power", "settings.power-page.sleep-kind", "suspend standby s3 s0"},
        {"power", "settings.power-page.hibernate-after", "suspend disk swap"},
        {"power", "settings.power-page.later", "schedule timer turn off"},
        {"power", "settings.power-page.rules", "app rules background apps battery"},
        {"power", "settings.power-page.health", "battery capacity cycles wear"},
        {"power", "settings.power-page.since", "screen on time usage chart"},
        {"keyboard", {}, "typing keys"},
        {"keyboard", "settings.input.keyboard.layout", "input source language qwerty nepali"},
        {"keyboard", "settings.input.keyboard.variant", "layout dvorak colemak"},
        {"keyboard", "settings.input.keyboard.held", "repeat rate delay speed"},
        {"keyboard", "settings.input.keyboard.numlock", "number pad"},
        {"keyboard", "settings.input.keyboard.mac-edit-shortcuts", "command cmd mac"},
        {"keyboard", "settings.input.keyboard.track-layout", "remember input source per window"},
        {"keyboard", "settings.input.keyboard.caps-lock", "escape ctrl remap"},
        {"keyboard", "settings.input.keyboard.compose", "accents special characters"},
        {"mouse", {}, "pointer trackpad cursor"},
        {"mouse", "settings.input.pointer.theme", "mouse arrow cursor theme"},
        {"mouse", "settings.input.pointer.size", "mouse arrow bigger cursor"},
        {"mouse", "settings.input.pointer.hide-while-typing", "mouse cursor"},
        {"mouse", "settings.input.pointer.hide-after", "mouse cursor"},
        {"mouse", "settings.input.pointer.middle-click-paste", "mouse primary selection"},
        {"mouse", "settings.input.touchpad.enabled", "trackpad disable"},
        {"mouse", "settings.input.touchpad.tap", "trackpad touchpad"},
        {"mouse", "settings.input.touchpad.natural-scroll", "trackpad touchpad mouse reverse direction"},
        {"mouse", "settings.input.touchpad.scroll-speed", "trackpad touchpad"},
        {"mouse", "settings.input.touchpad.disable-while-typing", "trackpad touchpad palm"},
        {"mouse", "settings.input.touchpad.click-method", "trackpad touchpad click method"},
        {"mouse", "settings.input.touchpad.left-handed", "mouse swap buttons"},
        {"mouse", "settings.input.accel-profile", "mouse touchpad flat adaptive profile"},
        {"mouse", "settings.gestures.title", "touchpad trackpad swipe pinch fingers workspaces overview volume"},
        {"mouse", "settings.input.touchpad.natural-swipe", "trackpad gestures reverse direction"},
        {"mouse", "settings.input.tablet", "pen stylus wacom drawing"},
        {"shortcuts", {}, "keybinds hotkeys keyboard keys"},
        {"printers", {}, "print scanner cups"},
        {"printers", "settings.printers.nearby", "add new print address"},
        {"devices", {}, "android link pair share"},
        {"windows", {}, "tiling workspaces snapping title bar overview hot corners"},
        {"windows", "settings.window-rules.title", "window rules always open workspace float size remember"},
        {"launcher", {}, "start menu clipboard search super"},
        {"screenshot", {}, "capture print screen"},
        {"screenshot", "settings.screenshot-page.text", "ocr copy text picture script"},
        {"default-apps", {}, "open with applications"},
        {"default-apps", "settings.default-apps.web-browser", "default internet links firefox chrome"},
        {"default-apps", "settings.default-apps.mail", "default email"},
        {"default-apps", "settings.default-apps.file-manager", "default folders"},
        {"default-apps", "settings.default-apps.terminal", "default console shell"},
        {"default-apps", "settings.default-apps.text-editor", "default notes code"},
        {"default-apps", "settings.default-apps.image-viewer", "default photos pictures"},
        {"default-apps", "settings.default-apps.video-player", "default movies"},
        {"default-apps", "settings.default-apps.music-player", "default audio songs"},
        {"default-apps", "settings.default-apps.pdf-viewer", "default documents"},
        {"privacy", {}, "permissions"},
        {"sign-in", {}, "login security"},
        {"sign-in", "settings.privacy.password", "change login passcode"},
        {"sign-in", "settings.privacy.face-unlock", "camera login"},
        {"sign-in", "settings.privacy.fingerprint", "login touch id"},
        {"privacy", "settings.privacy.app-access",
         "permissions camera location screenshots screen sharing remote control"},
        {"privacy", "settings.privacy.screen-input", "permissions remote record"},
        {"privacy", "settings.privacy.global-shortcuts", "permissions keys apps"},
        {"accessibility", {}, "assistive vision hearing sticky slow bounce mouse keys dwell hover click zoom magnifier"},
        {"accessibility", "settings.accessibility.read-aloud", "speak text to speech voice"},
        {"accessibility", "settings.accessibility.live-captions", "subtitles deaf hearing transcribe"},
        {"accessibility", "settings.accessibility.voice-typing", "dictation speech to text microphone"},
        {"date-time", {}, "calendar clock"},
        {"date-time", "settings.datetime.automatic", "internet ntp clock"},
        {"date-time", "settings.datetime.timezone", "region city clock"},
        {"date-time", "settings.datetime.first-weekday", "calendar monday sunday"},
        {"date-time", "settings.datetime.nepali-calendar", "bs patro"},
        {"date-time", "settings.datetime.show-events", "calendar"},
        {"date-time", "settings.datetime.add-account", "calendar caldav icloud"},
        {"language", {}, "locale"},
        {"language", "settings.language.language", "locale translation english nepali"},
        {"language", "settings.language.region", "locale formats currency units"},
        {"language", "settings.language.keyboard-layout", "greeter password"},
        {"software-update", {}, "upgrade packages version"},
        {"update-options", "settings.update.channel", "channel stable early own source"},
        {"update-options", "settings.update.history", "log packages"},
        {"update-options", "settings.update.check-daily", "automatic upgrade"},
        {"update-options", "settings.update.snapshots", "rollback restore backup"},
        {"about", {}, "computer device information"},
        {"about", "settings.about.processor", "cpu hardware"},
        {"about", "settings.about.graphics", "gpu hardware driver"},
        {"about", "settings.about.memory", "ram hardware"},
        {"about", "settings.about.storage", "disk space free hardware"},
        {"about", "settings.about.system", "version kernel distribution"},
        {"about", "settings.about.rename", "computer name hostname"},
        {"about", "settings.about.legal", "license"},
        {"services", {}, "background"},
        {"services", "settings.services-page.background", "autostart startup login apps"},
        {"services", "settings.services-page.media", "music video"},
        {"android", "settings.android.title", "apk phone play store waydroid"},
        {"android", "settings.android.first-answer", "android apps permission camera microphone location", "android"},
        {"android", "settings.android.stand-in-place", "android apps fake location gps", "android"},
        {"android", "settings.android.keep-running-all", "android apps background", "android"},
        {"android", "settings.android.keep-closed", "android apps closed open fast memory ready", "android"},
        {"android", "settings.android.one-alert", "android apps phone notifications twice", "android"},
        {"android", "settings.android.folders", "android apps files downloads pictures", "android"},
        {"android", "settings.android.parts", "android apps google webview arm translation voices", "android"},
        {"android", "settings.android.password-app", "android apps autofill bitwarden", "android"},
        {"android", "settings.android.blocked", "android apps ads trackers dns", "android"},
        {"android", "settings.android.problems", "android apps doctor repair", "android"},
        {"plugins", {}, "extensions add-ons"},
        {"plugins", "settings.plugins.get", "extensions add-ons store install"},
        {"automation", {}, "rules hooks scripts"},
        {"automation", "settings.automation.add", "hook script event when"},
        {"changes", {}, "undo history revert restore back"},
        {"problems", {}, "crash report logs"},
        {"users", {}, "account"},
        {"users", "settings.users.others", "account family guest"},
        {"users", "settings.users.add", "new account"},
    });

    int placeRank(const SettingsPlace& place, std::string_view title, std::string_view page, std::string_view query) {
      if (title == query || (place.label.empty() && (place.part == query || page == query))) {
        return 0;
      }
      if (title.starts_with(query) || (' ' + std::string(query) + ' ').contains(' ' + std::string(title) + ' ')) {
        return 1;
      }
      return title.contains(query) ? 2 : 4;
    }

    struct PlaceWords {
      std::string title;
      std::string page;
      std::string all;
    };

    // The words of kPlaces in the shown language, folded for search. They stay the same from one typed letter to the
    // next, and the launcher asks at each.
    const std::vector<PlaceWords>& placeWords() {
      static std::string language;
      static std::vector<PlaceWords> words;
      if (!words.empty() && language == i18n::Service::instance().language()) {
        return words;
      }
      language = i18n::Service::instance().language();
      words.clear();
      words.reserve(kPlaces.size());
      for (const auto& place : kPlaces) {
        std::string title = StringUtils::foldForSearch(settingsPlaceTitle(place));
        std::string page = StringUtils::foldForSearch(i18n::tr(settingsPageLabelKey(*settingsPageFromId(place.part))));
        const std::string part =
            StringUtils::foldForSearch(i18n::tr(settingsPartTitleKey(*settingsPartFromId(place.part))));
        std::string all =
            title + ' ' + part + ' ' + page + ' ' + std::string(place.part) + ' ' + std::string(place.words);
        words.push_back({.title = std::move(title), .page = std::move(page), .all = std::move(all)});
      }
      return words;
    }

  } // namespace

  std::span<const SettingsPlace> settingsPlaces() { return kPlaces; }

  std::string settingsPlaceTitle(const SettingsPlace& place) {
    return i18n::tr(
        place.label.empty() ? settingsPartTitleKey(*settingsPartFromId(place.part)) : std::string(place.label)
    );
  }

  std::vector<PlaceHit> matchPlaces(std::string_view text) {
    const std::string query = normalizedSettingQuery(text);
    std::vector<PlaceHit> hits;
    if (query.empty()) {
      return hits;
    }
    for (const auto& [place, words] : std::views::zip(kPlaces, placeWords())) {
      const std::string& title = words.title;
      const bool matches =
          std::ranges::all_of(std::views::split(std::string_view(query), ' '), [&words](const auto& word) {
            return words.all.contains(std::string_view(word));
          });
      // A row that only its page's name matches is found by opening that page.
      const bool own = place.label.empty()
          || std::ranges::any_of(std::views::split(std::string_view(query), ' '), [&](const auto& word) {
                         return title.contains(std::string_view(word)) || place.words.contains(std::string_view(word));
                       });
      const bool here = !place.label.starts_with("settings.android.") || AndroidModel::available();
      if (matches && own && here) {
        hits.push_back({.place = &place, .rank = placeRank(place, title, words.page, query)});
      }
    }
    std::ranges::stable_sort(hits, {}, &PlaceHit::rank);
    return hits;
  }

  std::string settingsPlaceId(const SettingsPlace& place) {
    return std::string(kIdPrefix)
        + std::string(place.part)
        + (place.label.empty() ? "" : "/" + std::string(place.label));
  }

  const SettingsPlace* settingsPlaceFromId(std::string_view id) {
    const auto it = std::ranges::find(kPlaces, id, settingsPlaceId);
    return it == kPlaces.end() ? nullptr : &*it;
  }

} // namespace settings
