#pragma once

#include "engine/modules/catalog.hpp"

namespace maha::modules {

void validate_editor_metadata(const Json& manifest, std::string_view source);
const Json* runtime_fields(const Json& manifest);
bool accepts_parameter(const Json& field, const Json& value);
Json module_selection(const Catalog& catalog, const Json& project, const std::string& owner, bool enabled);
Json activation_order(const Catalog& catalog, const Json& project);

// The resolver checks an optional module's proposed graph before enabling its control.
Json module_parameters(const Catalog& catalog, const Json& project, const Json& activation_order);
Json runtime_parameters(const Json& parameters);

namespace detail {
Json parameter_values(const Catalog& catalog, const Json& project, const Json& activation_order);
}

}
