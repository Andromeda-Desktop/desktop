#include "app/shell_feature.h"
#include "shell_feature_list.h"

namespace shell_features {

#define X(name) std::unique_ptr<Feature> name(ShellServices& services);
  SHELL_FEATURES
#undef X

  std::vector<std::unique_ptr<Feature>> makeAll(ShellServices& services) {
    std::vector<std::unique_ptr<Feature>> features;
#define X(name) features.push_back(name(services));
    SHELL_FEATURES
#undef X
    return features;
  }

} // namespace shell_features
