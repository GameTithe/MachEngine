#pragma once

#include "engine/contracts/primitive_mesh.hpp"
#include "engine/kernel/kernel.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace maha::world {

using AssetResolver = std::function<bool(const kernel::Uuid&)>;

class AssetId {
public:
    static kernel::Result<AssetId> parse(std::string_view value, const AssetResolver& resolve = {})
    {
        if (contracts::primitive_mesh(value)) return AssetId(std::string(value));
        if (resolve) {
            const auto id = kernel::Uuid::parse(value);
            if (id && resolve(*id)) return AssetId(id->str());
        }
        return std::unexpected(kernel::Diagnostic{"E_SCENE_ASSET", "Unknown scene asset", std::string(value)});
    }

    const std::string& value() const noexcept { return value_; }

    std::optional<contracts::PrimitiveMeshView> primitive_mesh() const { return contracts::primitive_mesh(value_); }

private:
    explicit AssetId(std::string value) : value_(std::move(value)) {}
    std::string value_;
};

}
