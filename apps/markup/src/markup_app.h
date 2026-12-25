#pragma once

#include "app/desk_app.h"
#include "markup_window.h"

#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <vector>

namespace markup_app {

  // Serves dev.andromeda.Markup1 (markup_wire.h) to the shell: a window for each picture.
  class MarkupApp final : public DeskApp {
  public:
    MarkupApp();
    ~MarkupApp() override;

  private:
    void startup() override;
    void activate(const std::string& activationToken) override;
    AppWindow& createWindow() override;
    void windowClosed(AppWindow& window) override;

    void registerCommands();
    // `failed` runs instead of `answer` when no window opens.
    void edit(MarkupWindow::Request request, MarkupWindow::Answer answer, const std::function<void()>& failed);
    [[nodiscard]] MarkupWindow* active() const;

    std::vector<std::unique_ptr<MarkupWindow>> m_open;
    std::unique_ptr<sdbus::IObject> m_object;
  };

} // namespace markup_app
