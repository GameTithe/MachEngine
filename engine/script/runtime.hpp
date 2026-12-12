#pragma once

#include "engine/kernel/kernel.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace maha::world { class PlayWorld; }

namespace maha::script {

struct ModuleSource {
    std::string name;
    std::string source;
    std::string path;
    std::vector<std::string> imports;
};

struct Limits {
    std::size_t memory_bytes{16 * 1024 * 1024};
    std::uint32_t interrupts_per_call{10000};
    std::size_t commands_per_call{256};
    std::size_t timers{1024};
};

class Runtime {
public:
    static kernel::Result<std::unique_ptr<Runtime>> create(
        world::PlayWorld& world, std::span<const ModuleSource> modules,
        std::span<const std::string> selected_modules, Limits limits = {});

    ~Runtime();
    kernel::Result<void> start();
    kernel::Result<void> fixed_update();
    kernel::Result<void> stop();
    [[nodiscard]] std::uint64_t tick() const;
    [[nodiscard]] std::size_t pending_timers() const;

private:
    struct Impl;
    explicit Runtime(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}
