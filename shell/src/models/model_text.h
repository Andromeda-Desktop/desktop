#pragma once

#include "models/model_list.h"

#include <cstdint>
#include <string>

// The words for a model's size and failed download, in Settings and in the island's notices.
[[nodiscard]] std::string modelSizeText(std::uint64_t bytes);
[[nodiscard]] std::string modelFailureText(ModelFailure failure, const std::string& size);
