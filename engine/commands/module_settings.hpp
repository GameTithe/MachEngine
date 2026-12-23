#pragma once

#include "engine/modules/parameters.hpp"

namespace maha::commands {

// A wizard may hold edits for a temporarily hidden camera or a disabled field.
// Only its currently applicable edits become part of the create request.
modules::Json set_module_settings(const modules::Catalog& catalog, modules::Json& project,
                                  const modules::Json& values, bool preview = false);
void set_module_setting(const modules::Catalog& catalog, modules::Json& project, std::string_view key,
                        const modules::Json& value);

}
