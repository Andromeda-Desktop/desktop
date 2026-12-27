#pragma once

#include "dbus/file_manager1.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>

class NotificationManager;
class SessionBus;

// Tells the user that a file was saved. A tap on the message opens the file; a button shows it in its folder.
class SavedFileNotices {
public:
  SavedFileNotices(NotificationManager& notifications, SessionBus* bus);
  SavedFileNotices(const SavedFileNotices&) = delete;
  SavedFileNotices& operator=(const SavedFileNotices&) = delete;

  void tell(std::string summary, std::string body, std::filesystem::path file);

private:
  NotificationManager& m_notifications;
  FileManager1 m_fileManager;
  std::unordered_map<std::uint32_t, std::filesystem::path> m_files;
  // The manager keeps its callbacks for good.
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
