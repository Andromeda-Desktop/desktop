#pragma once

#include "shell/settings/settings_row_pieces.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

class Flex;
class Renderer;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  struct NewUserDraft {
    std::string fullName;
    std::string login;
    std::string password;
    std::string verify;
    bool admin = false;
    bool loginEdited = false;
    bool busy = false;
    std::string error;
  };

  struct SettingsUsersContext {
    float scale = 1.0F;
    // The part's rows, those that show now: the account's picture.
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    std::string avatar; // the picture's file; empty for none
    // "users:<title>" for the New User page, "user:<name>\t<uid>" for one user's page, else empty.
    std::string detail;
    // Null when AccountsService is missing: no Add User button.
    NewUserDraft* draft = nullptr;
    // Draws the other people, which stand under the ways to unlock, not the own account above them.
    bool others = false;
    OpenPart parts;
    // The user page asks in an alert before it deletes; the text is the error of a failed delete.
    bool deleteBusy = false;
    std::string deleteError;
    std::function<void(unsigned uid, std::string login)> confirmDelete;
    std::function<void(unsigned uid)> deleteUser;
    std::function<void(std::string)> openDetail;
    // Validates the draft, then creates the user.
    std::function<void()> create;
    std::function<void()> back;
    std::function<void()> rebuild;
    std::function<void()> choosePicture;
    // Null when AccountsService is missing: no "Edit name" button. The error is that of the last try.
    std::function<void(std::string)> rename;
    std::string renameError;
    // Login Screen card: installed display managers (unit, name), the active unit, and the switch. Shown with two or
    // more installed. The status line says the change applies at the next start, or why it failed.
    std::vector<std::pair<std::string, std::string>> loginScreens;
    std::string activeLoginScreen;
    std::string loginScreenStatus;
    bool loginScreenError = false;
    std::function<void(std::string unit)> switchLoginScreen;
  };

  // The accounts: your own and its picture, or the other login users; or the New User page, or one user's.
  void addSettingsUsers(Flex& content, const SettingsUsersContext& ctx);

  // Lowercase ASCII login from a full name ("Ada Lovelace" -> "ada"); empty when none can be made.
  [[nodiscard]] std::string loginFromName(const std::string& fullName);
  [[nodiscard]] bool validLogin(const std::string& login);

} // namespace settings
