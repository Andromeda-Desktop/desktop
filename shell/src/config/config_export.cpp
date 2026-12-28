#include "config/config_export.h"

#include "config/schema/config_sections.h"

namespace config_export {
  namespace schema = andromeda::config::schema;

  toml::table serialize(const Config& config) {
    toml::table root;

    for (const schema::SectionSpec& spec : schema::sections()) {
      root.insert_or_assign(spec.name, spec.write(config));
    }

    return root;
  }

} // namespace config_export
