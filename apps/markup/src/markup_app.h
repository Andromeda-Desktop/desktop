#pragma once

#include "app/desk_app.h"
#include "markup_window.h"

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <sdbus-c++/sdbus-c++.h>
#include <thread>
#include <vector>

namespace markup_app {

  // Serves dev.andromeda.Markup1 (markup_wire.h) to the shell: a window for each picture.
  class MarkupApp final : public DeskApp {
  public:
    MarkupApp();
    ~MarkupApp() override;

  private:
    void exportObjects(SessionBus& bus) override;
    void startup() override;
    void shutdown() override;
    void activate(const std::string& activationToken) override;
    AppWindow& createWindow() override;
    void windowClosed(AppWindow& window) override;

    void registerCommands();
    // `failed` runs instead of `answer` when no window opens.
    void edit(MarkupWindow::Request request, MarkupWindow::Answer answer, const std::function<void()>& failed);
    void handOver(MarkupWindow::Export job);
    void exportLoop();
    void flushExports();
    void drainExports();
    [[nodiscard]] MarkupWindow* active() const;

    struct ExportJob {
      MarkupWindow::Export request;
      DeskApp::Lease lease;
    };
    struct ReadyExport {
      ExportJob job;
      markup::Picture picture;
    };

    std::vector<std::unique_ptr<MarkupWindow>> m_open;
    std::unique_ptr<sdbus::IObject> m_object;

    std::mutex m_exportMutex;
    std::condition_variable m_exportWake;
    std::deque<ExportJob> m_pendingExports;
    std::deque<ReadyExport> m_readyExports;
    bool m_exportStop = false;
    std::thread m_exportThread;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace markup_app
