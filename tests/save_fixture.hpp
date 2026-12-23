#pragma once

#include "engine/save/slot.hpp"

#include <filesystem>
#include <stdexcept>

namespace maha::save {

// Tests never resolve the production per-user game-data directory.
struct TestFolder {
    std::filesystem::path root = std::filesystem::temp_directory_path() / ("MachStudio-save-" + kernel::Uuid::generate().str());

    TestFolder()
    {
        if (!std::filesystem::create_directory(root)) throw std::runtime_error("Cannot create isolated save fixture");
    }
    Slot slot() const
    {
        Slot result;
        result.test_root_ = root;
        return result;
    }
    std::filesystem::path game(const kernel::Uuid& project) const
    {
        return root / "MachEngine" / "Games" / project.str();
    }
};

}
