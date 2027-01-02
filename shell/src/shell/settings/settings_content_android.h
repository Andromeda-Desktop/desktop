#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class AndroidModel;
class Flex;
class Node;

namespace android {
  struct App;
}

namespace settings {

  // The pages of Android apps, which open from the line on Apps and tools: all of them, one app with its space and the
  // places it reached, the phone's, and Advanced with the pages under it. Each is a detail, "<kind>:<title>" with what it
  // is about after a tab; a page under an app's has the app's name and then its package.
  namespace android_page {
    inline constexpr std::string_view kMain = "android:";
    inline constexpr std::string_view kApp = "android-app:";
    inline constexpr std::string_view kSpace = "android-space:";
    inline constexpr std::string_view kReached = "android-reached:";
    inline constexpr std::string_view kPhone = "android-phone:";
    inline constexpr std::string_view kAdvanced = "android-advanced:";
    inline constexpr std::string_view kBlocked = "android-blocked:";
    inline constexpr std::string_view kProxy = "android-proxy:";
    inline constexpr std::string_view kVpn = "android-vpn:";
    inline constexpr std::string_view kGoogle = "android-google:";
    inline constexpr std::string_view kPowers = "android-powers:";
    inline constexpr std::string_view kUsed = "android-used:";
    inline constexpr std::string_view kProblems = "android-problems:";

    [[nodiscard]] bool owns(std::string_view detail);
    [[nodiscard]] std::string mainDetail();
    [[nodiscard]] std::string appDetail(const android::App& app);
    // The package of the app a detail is, else empty.
    [[nodiscard]] std::string_view packageOf(std::string_view detail);
    // The page a detail opened from, else empty: the line on Apps and tools.
    [[nodiscard]] std::string parentOf(std::string_view detail);
    // That page's name.
    [[nodiscard]] std::string parentTitle(std::string_view detail);
  } // namespace android_page

  struct SettingsAndroidContext {
    float scale = 1.0F;
    AndroidModel* model = nullptr;
    std::string detail;
    // One alert when the phone has the app too.
    bool oneAlert = true;
    std::function<void(bool)> setOneAlert;
    std::function<void(std::string)> openDetail;
    std::function<void(std::string page)> openPage;
    // Null where there is no such icon (yet).
    std::function<std::unique_ptr<Node>(const std::string& desktopId, float size)> appIcon;
    std::function<std::unique_ptr<Node>(const std::string& package, float size)> phoneIcon;
    // Who records right now: app name and "microphone" or "camera".
    std::vector<std::pair<std::string, std::string>> recording;
    std::function<void()> chooseFile;
    std::function<void()> openLink;
    std::function<void()> openOrigins; // the store's page for where apps come from; null without the store
    std::function<void(const android::App&)> clearFiles;
    std::function<void(const android::App&)> tellTrouble;
    // What else can be done with an app, in a menu under the button.
    std::function<void(const Node* button, const android::App&)> appMenu;
    std::function<void()> reset;         // asks first
    std::shared_ptr<std::string> filter; // of the phone's apps; outlives a rebuild
    std::function<void()> filterChanged;
  };

  // At the end of the page's title.
  [[nodiscard]] std::unique_ptr<Node> androidTitleActions(const SettingsAndroidContext& ctx);
  // Before the page's title: one app's icon.
  [[nodiscard]] std::unique_ptr<Node> androidTitleIcon(const SettingsAndroidContext& ctx);
  // After it: that the app runs.
  [[nodiscard]] std::unique_ptr<Node> androidTitleState(const SettingsAndroidContext& ctx);
  void addSettingsAndroid(Flex& content, const SettingsAndroidContext& ctx);
  // How many apps there are, for the row that opens it all; empty until that is known.
  [[nodiscard]] std::string androidValue(const AndroidModel& model);

} // namespace settings
