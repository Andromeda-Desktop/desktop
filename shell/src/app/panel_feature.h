#pragma once

#include "app/shell_feature.h"
#include "shell/panel/panel.h"

#include <functional>
#include <memory>
#include <string>

// A feature that is one panel. `make` runs when the panel first opens.
[[nodiscard]] std::unique_ptr<shell_features::Feature>
panelFeature(std::string id, std::function<std::unique_ptr<Panel>()> make);
