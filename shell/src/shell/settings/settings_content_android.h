#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>

class AndroidModel;
class Flex;
class Node;

namespace android {
  struct App;
}

namespace settings {

  // The pages of Android apps, which open from the line on Apps and tools: all of them, one app, the phone's, blocked
  // addresses, and problems. Each is a detail, "<kind>:<title>" with what it is about after a tab.
  namespace android_page {
    inline constexpr std::string_view kMain = "android:";
    inline constexpr std::string_view kApp = "android-app:";
    inline constexpr std::string_view kPhone = "android-phone:";
    inline constexpr std::string_view kBlocked = "android-blocked:";
    inline constexpr std::string_view kProblems = "android-problems:";

    [[nodiscard]] bool owns(std::string_view detail);
    [[nodiscard]] std::string mainDetail();
    [[nodiscard]] std::string appDetail(const android::App& app);
    // The package a detail is about, else empty.
    [[nodiscard]] std::string_view packageOf(std::string_view detail);
    // The page a detail opened from, else empty: the line on Apps and tools.
    [[nodiscard]] std::string parentOf(std::string_view detail);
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
    std::function<void()> chooseFile;
    std::function<void()> openLink;
    std::function<void(const android::App&)> remove;
    std::function<void(const android::App&)> clearFiles;
    std::function<void(const android::App&)> tellTrouble;
    std::function<void()> reset;         // asks first
    std::shared_ptr<std::string> filter; // of the phone's apps; outlives a rebuild
    std::function<void()> filterChanged;
  };

  // At the end of the page's title.
  [[nodiscard]] std::unique_ptr<Node> androidTitleActions(const SettingsAndroidContext& ctx);
  // Before the page's title: one app's icon.
  [[nodiscard]] std::unique_ptr<Node> androidTitleIcon(const SettingsAndroidContext& ctx);
  void addSettingsAndroid(Flex& content, const SettingsAndroidContext& ctx);
  // How many apps there are, for the row that opens it all; empty until that is known.
  [[nodiscard]] std::string androidValue(const AndroidModel& model);

} // namespace settings
