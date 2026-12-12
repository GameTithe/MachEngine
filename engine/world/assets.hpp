#pragma once

#include "engine/contracts/primitive_mesh.hpp"
#include "engine/kernel/kernel.hpp"

#include <string>
#include <string_view>
#include <utility>

namespace maha::world {

class AssetId {
public:
    static kernel::Result<AssetId> parse(std::string_view value)
    {
        if (!contracts::primitive_mesh(value)) {
            return std::unexpected(kernel::Diagnostic{"E_SCENE_ASSET", "Unknown primitive asset", std::string(value)});
        }
        return AssetId(std::string(value));
    }

    const std::string& value() const noexcept { return value_; }

    contracts::PrimitiveMeshView mesh() const { return contracts::primitive_mesh(value_).value(); }

private:
    explicit AssetId(std::string value) : value_(std::move(value)) {}
    std::string value_;
};

}
