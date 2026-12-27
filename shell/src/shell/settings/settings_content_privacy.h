#pragma once

#include "shell/settings/global_shortcuts_page_state.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

class Flex;
class Node;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  // The Password page's fields; they live in the window so a rebuild keeps the typed text.
  struct PasswordDraft {
    std::string current;
    std::string next;
    std::string verify;
    bool busy = false;
    // Green after a change, red after a refusal.
    std::string status;
    bool statusError = false;
  };

  // One App Access row: a portal permission store table and the apps it holds.
  struct AccessKindView {
    std::string table;
    std::string titleKey;
    std::string glyph;
    // Saved screen-sharing tokens: they can only be removed, not allowed again.
    bool tokens = false;
    bool loaded = false;
    struct App {
      std::string id;
      std::string label;
      bool allowed = false;
    };
    std::vector<App> apps;
  };

  // Apps the user gave screen and input access (compositor trusted-binaries).
  struct TrustedAppsView {
    // Unavailable: the compositor has no trusted-binaries IPC, so no row and no page.
    enum class Load : uint8_t { NotLoaded, Unavailable, Ready };
    Load load = Load::NotLoaded;
    // Canonical absolute paths, in the order they were added.
    std::vector<std::string> paths;
  };

  struct SettingsPrivacyContext {
    float scale = 1.0F;
    // The sign-in part of Users and password; else the Privacy page.
    bool signIn = false;
    // The part's rows, those that show now.
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    // "privacy:<title>\t<kind>" (kind face, finger, password, access:<table>, global-shortcuts, trusted-apps or rename; rename's title is the face name), else empty.
    std::string detail;
    // False without a system bus: the Sign-in rows show "Not available" and open nothing.
    bool biometricsKnown = false;
    bool facePresent = false;
    bool fingerPresent = false;
    bool fprintdMissing = false;
    std::vector<std::string> faces;
    // fprintd finger ids ("right-index-finger").
    std::vector<std::string> fingers;
    // The last add, rename or remove error; empty when it worked.
    std::string status;
    bool faceUnlock = false;
    bool faceOnRequest = true;
    bool fingerprintUnlock = false;
    // pam_gaze in /etc/pam.d/sudo and the helper are installed: the "Admin prompts" switch shows.
    bool faceAdminKnown = false;
    bool faceAdmin = false;
    std::function<void(bool)> setFaceAdmin;
    // The helper is installed: the fingerprint "Admin prompts" switch shows.
    bool fingerAdminKnown = false;
    bool fingerAdmin = false;
    std::function<void(bool)> setFingerAdmin;
    std::function<void(std::string)> openDetail;
    std::function<void()> back;
    std::function<void(std::vector<std::string> path, bool value)> setBool;
    // Open the enrollment sheet (Settings window) and start the enrollment.
    std::function<void()> addFace;
    std::function<void()> addFinger;
    std::function<void(std::string name)> removeFace;
    std::function<void(std::string from, std::string to)> renameFace;
    std::function<void(std::string finger)> removeFinger;
    PasswordDraft* password = nullptr;
    // Empty without a session bus: no App Access card.
    std::vector<AccessKindView> access;
    std::function<void(std::string table, std::string app, bool allowed)> setAccess;
    // Null when the compositor has no global-shortcuts IPC: no row, no page.
    const global_shortcuts::State* shortcuts = nullptr;
    std::function<void(global_shortcuts::Event)> shortcutEvent;
    // Apps whose card the user opened or closed against its default.
    const std::set<std::string>* toggledShortcutApps = nullptr;
    std::function<void(std::string app)> toggleShortcutApp;
    std::function<std::string(const std::string& app)> appName;
    std::function<std::unique_ptr<Node>(const std::string& app, float size)> appIcon;
    const TrustedAppsView* trustedApps = nullptr;
    std::function<void()> addTrustedApp;
    std::function<void(std::string path)> removeTrustedApp;
    std::function<void()> openKeyboardShortcuts;
    std::function<void()> changePassword;
    // The city that was found while the location is found by itself; empty while there is none.
    std::string foundCity;
    bool locationFailed = false;
    // Both empty where there is nothing to open.
    std::function<void()> openScreenTime;
    std::function<void()> openSignIn;
  };

  // The ways to sign in, or the Privacy page's app access card; or the page behind one of their rows.
  void addSettingsPrivacy(Flex& content, const SettingsPrivacyContext& ctx);

} // namespace settings
