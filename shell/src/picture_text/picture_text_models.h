#pragma once

#include "dbus/picture_text/picture_text_client.h"
#include "models/model_list.h"

#include <string>
#include <vector>

// How one read of a picture ended: Ended of org.andromeda.PictureText1 with the read lines put together.
struct PictureTextRead {
  picture_text::End end = picture_text::End::Done;
  std::string text;                 // joined as Keep Line Breaks says
  std::vector<std::string> missing; // names of the script models the picture seems to need
};

// The script models of org.andromeda.PictureText1.
using PictureTextModels = ModelList<picture_text::Client>;
