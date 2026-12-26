#pragma once

#include "ui/files/photo_edit.h"

#include <optional>
#include <string_view>

// Develops a camera's raw file with andromeda-raw, a process of its own without files or network: a file can come from
// anywhere, and what reads it is large.
namespace photo_raw {

  struct Photo {
    photo_edit::Picture shown;  // looks like the camera's own picture
    photo_edit::Picture beyond; // photo_edit::Beyond
  };
  // `camera`: the upright picture the camera kept in the file, as sRGB; empty when it kept none. Blocks for seconds. None when
  // it cannot be done: no LibRaw, a kind of file it doesn't know, or too little memory.
  [[nodiscard]] std::optional<Photo> developed(std::string_view file, const photo_edit::Picture& camera);

} // namespace photo_raw
