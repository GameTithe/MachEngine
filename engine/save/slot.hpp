#pragma once

#include "engine/contracts/arena_checkpoint.hpp"

#include <filesystem>
#include <map>
#include <string>

namespace maha::save {

struct Build {
    kernel::Uuid project;
    std::string artifact_sha256;
    std::map<std::string, std::string> versions;
};

struct Result {
    arena::Checkpoint state;
    bool migrated{};
    bool backup{};
};

class Slot {
public:
    static constexpr unsigned format = 2;
    static constexpr unsigned max_bytes = 65536;

    Result write(const Build& build, const arena::Checkpoint& state) const;
    Result read(const Build& build) const;

private:
    friend struct TestFolder;
    std::filesystem::path test_root_;
};

}
