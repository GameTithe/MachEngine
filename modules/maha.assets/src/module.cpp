#include "engine/contracts/render_snapshot.hpp"
#include "engine/modules/module_host.hpp"
#include "engine/world/assets.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dassets()
{
    return ModuleDefinition{
        .id = "maha.assets",
        .register_services = [](ModuleContext& context) {
            context.service("asset.registry", [] {
                for (const auto mesh : {contracts::cube_mesh, contracts::triangle_mesh}) {
                    const auto asset = world::AssetId::parse(mesh);
                    if (!asset || asset->primitive_mesh()->indices.empty()) {
                        throw std::logic_error("Foundation primitive asset is missing");
                    }
                }
            });
        },
    };
}

}
