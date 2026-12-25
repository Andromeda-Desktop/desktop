#pragma once

#include "dbus/andromeda/speech_client.h"
#include "models/model_list.h"

// The voices and languages the speech service knows, for the Settings pages.
class SpeechModels : public ModelList<SpeechClient> {
public:
  using ModelList::ModelList;
};
