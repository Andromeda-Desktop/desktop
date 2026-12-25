#include "app/picture_text_features.h"

#include "cli/schema_msg.h"
#include "clipboard/clipboard_service.h"
#include "core/deferred_call.h"
#include "ipc/ipc_service.h"

#include <format>
#include <utility>

PictureTextFeatures::PictureTextFeatures(std::unique_ptr<picture_text::Client> client, Services services)
    : m_services(std::move(services)), m_client(std::move(client)),
      m_models(*m_client, [this] {
        m_copy.modelsChanged();
        m_services.modelsChanged();
      }),
      m_copy(m_models, copyHooks()) {
  m_models.follow([this](const std::string& name, ModelFailure failure) { m_copy.downloadFailed(name, failure); });
}

CopyText::Hooks PictureTextFeatures::copyHooks() {
  return {
      .copy = [this](const std::string& text) { return m_services.clipboard.copyText(text); },
      .readAloud = m_services.readAloud,
      .openSettings = [this] { m_services.openSettings(); },
      .changed = [this] { refresh(); },
      .wake = [this](std::optional<std::chrono::milliseconds> delay) {
        if (delay.has_value()) {
          m_timer.start(*delay, [this] { m_copy.tick(); });
        } else {
          m_timer.stop();
        }
      },
  };
}

void PictureTextFeatures::refresh() {
  if (std::exchange(m_refreshing, true)) {
    return;
  }
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_refreshing = false;
    m_services.activityChanged();
  });
}

void PictureTextFeatures::copyTextFromScreen() { m_copy.reportUnavailable(); }

void PictureTextFeatures::registerIpc(IpcService& ipc) {
  const auto& command = noctalia::cli::msg::copyText;
  ipc.bind(command, [this, name = command.name](const std::string& args) -> std::string {
    if (args.find_first_not_of(" \t\r\n") != std::string::npos) {
      return std::format("error: {} takes no arguments\n", name);
    }
    if (m_services.locked()) {
      return "error: the session is locked\n";
    }
    copyTextFromScreen();
    return "ok\n";
  });
}
