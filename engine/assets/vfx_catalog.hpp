#pragma once

#include "engine/modules/catalog.hpp"

namespace maha::assets {

// Only the active, content-addressed effects cross the Player/package boundary.
struct VfxCatalog {
    modules::Json effects = modules::Json::array();
    std::map<std::string, std::string> documents;
    std::size_t project_bindings{};
    modules::Json active_manifest() const;
};

VfxCatalog read_vfx_catalog(const std::filesystem::path& project, const modules::Json& settings = {});
void stage_vfx(const VfxCatalog& catalog, const std::filesystem::path& stage);

}
