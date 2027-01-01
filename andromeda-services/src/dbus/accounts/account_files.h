#pragma once

#include <string>
#include <sys/types.h>

// What the system's files say about an account, without starting accounts-daemon: it stays once started, and rereads
// the whole login record each time a terminal opens.

// The account picture of `login`: AccountsService's copy (GNOME and KDE settings write it, every user may read it),
// else `home`/.face when `home` is set; empty = none.
[[nodiscard]] std::string accountPicturePath(const std::string& login, const std::string& home = {});

// The GECOS full name (the field before the first comma); empty when unset.
[[nodiscard]] std::string accountRealName(uid_t uid);
