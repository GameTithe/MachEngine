#pragma once

#include "document.hpp"

namespace maha::studio {

Json motion_takes(const fs::path& root);
Json generated_models(const Draft& draft);
Json creation_context(const Document& doc, bool allow_art);
Json saved_motion(const Json& settings, const std::string& id, const Json& metadata);
Json compose(Document& document, const modules::Catalog& catalog, const Json& command,
             std::stop_token stop, const std::function<void(std::string)>& status);

}
