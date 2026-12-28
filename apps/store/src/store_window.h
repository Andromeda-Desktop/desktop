#pragma once

#include "app/desk_app.h"
#include "app/file_chooser.h"
#include "app/window_toast.h"
#include "core/timer_manager.h"
#include "store_data.h"
#include "store_pages.h"
#include "store_parts.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class FileWindow;
class Input;
class SoftwareUpdateService;
class StoreSidebar;
class SystemBus;
class SystemBusPollSource;

// The app store: one window over the store's service, and a small one for each downloaded app file that is opened.
class StoreWindow final : public DeskApp {
public:
  static constexpr const char* kAppId = "dev.andromeda.AppStore";

  StoreWindow();
  ~StoreWindow() override;

private:
  void startup() override;
  void activate(const std::string& activationToken) override;
  AppWindow& createWindow() override;
  void windowClosed(AppWindow& window) override;
  void open(const std::vector<std::string>& uris, const std::string& activationToken) override;
  void action(const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken) override;

  // What the store's own window is made from; a file that is opened needs none of it.
  void prepare();
  void openFile(const std::string& path, const std::string& activationToken);
  [[nodiscard]] StoreVisit& visit() { return *m_visits[m_at]; }
  void go(StoreRoute route);
  void step(int by);
  // The words in the field: a search page takes the place of the page they were typed on, and gives it back.
  void searchFor(const std::string& text);
  void showSearch();
  void focusSearch();
  void rebuild();
  // A rebuild for answers of the store: the ones that arrive together cause one.
  void rebuildSoon();
  // An answer that only some parts show: those take it over; a page that asked for it otherwise is built again.
  void answered(const std::string& answer);
  void launch(const std::string& id);
  // Starts the app of a desktop file from `from`.
  bool start(const std::string& launch, AppWindow& from);
  void remove(const std::vector<std::string>& ids, bool ownFiles);
  void saveApps();
  void bringApps();
  // A short message over the page; `undo` puts a button of that name on it.
  void showToast(const std::string& text, std::function<void()> undo = {}, std::chrono::seconds time = std::chrono::seconds(5));
  void syncToast();
  [[nodiscard]] desk::FileChooser& chooser();
  void pickSource(const StoreApp& app, Node& button);
  void askGoBack(const StoreUpdated& app);
  void writeReview(const StoreApp& app);
  void takeBackReview(const std::string& id);
  // The system's own updates, asked for when their page first shows.
  [[nodiscard]] SoftwareUpdateService* systemUpdates();
  static void openSettings(const char* page);
  void openLink(const std::string& address);
  void showNote(const std::string& title, const std::string& body);
  [[nodiscard]] std::unique_ptr<Node> buildSearch();
  [[nodiscard]] std::unique_ptr<Node> buildSidebar(float width);
  // The entry of the sidebar that the page stands under.
  [[nodiscard]] std::string section();

  std::unique_ptr<StoreData> m_data;
  // In this order: the service goes before the bus it talks over.
  std::unique_ptr<SystemBus> m_systemBus;
  std::unique_ptr<SystemBusPollSource> m_systemSource;
  std::unique_ptr<SoftwareUpdateService> m_systemUpdates;
  std::unique_ptr<StoreParts> m_parts;
  std::unique_ptr<StorePages> m_pages;
  // Behind and ahead of the page that shows; pages point into their own visit, so each stays where it is.
  std::vector<std::unique_ptr<StoreVisit>> m_visits;
  std::size_t m_at = 0;
  AppWindow* m_window = nullptr;
  std::vector<std::unique_ptr<FileWindow>> m_files;
  Input* m_field = nullptr;
  StoreSidebar* m_sidebar = nullptr;
  std::string m_typed;
  Timer m_searchDelay;
  Timer m_gather; // answers on their way to one rebuild
  bool m_wantsSearchFocus = false;
  std::unique_ptr<WindowToast> m_toast;
  Timer m_toastTimer;
  std::unique_ptr<desk::FileChooser> m_chooser;
};
