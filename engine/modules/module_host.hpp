#pragma once

#include "engine/kernel/kernel.hpp"

#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace maha::modules {

using kernel::OwnerToken;

enum class ResourceKind { service, subscription, job, timer, asset, system };
enum class LifecycleEvent { resolved, preparing, registering, activating, active,
                            deactivating, releasing, failed, cleanup_failed };

struct TraceEntry {
    std::string module;
    LifecycleEvent event;
    std::string detail;
};

std::string_view lifecycle_name(LifecycleEvent event) noexcept;

using ModuleAction = std::function<void()>;
class ModuleHost;

class ModuleContext {
public:
    ModuleContext(const ModuleContext&) = delete;
    ModuleContext& operator=(const ModuleContext&) = delete;

    [[nodiscard]] OwnerToken owner() const noexcept { return owner_; }
    [[nodiscard]] kernel::CancelToken cancellation() const;
    void service(std::string name, ModuleAction action);
    void track(ResourceKind kind, ModuleAction cleanup);

private:
    friend class ModuleHost;
    ModuleContext(ModuleHost& host, OwnerToken owner) noexcept : host_(host), owner_(owner) {}

    ModuleHost& host_;
    OwnerToken owner_;
};

using ModuleHook = std::function<void(ModuleContext&)>;

struct ModuleDefinition {
    std::string id;
    std::vector<std::string> dependencies;
    ModuleHook prepare;
    ModuleHook register_services;
    ModuleHook activate;
    ModuleHook deactivate;
    ModuleHook release;
};

class ModuleHost {
public:
    explicit ModuleHost(std::span<const ModuleDefinition> definitions);
    ~ModuleHost();

    ModuleHost(const ModuleHost&) = delete;
    ModuleHost& operator=(const ModuleHost&) = delete;

    [[nodiscard]] bool start(std::span<const std::string> activation_order);
    void stop() noexcept;

    [[nodiscard]] bool invoke(std::string_view service) const;
    [[nodiscard]] bool invoke(OwnerToken owner, std::string_view service) const;
    [[nodiscard]] OwnerToken owner_of(std::string_view module) const;
    [[nodiscard]] std::size_t resource_count(ResourceKind kind) const;
    [[nodiscard]] std::span<const TraceEntry> trace() const noexcept { return trace_; }

private:
    friend class ModuleContext;

    enum class HostState { idle, starting, running, stopping };
    enum class Stage { resolved, prepared, registered, activating, active, stopping };

    struct Resource {
        ResourceKind kind;
        ModuleAction cleanup;
    };

    struct Instance {
        const ModuleDefinition* definition;
        OwnerToken owner;
        kernel::CancelSource cancellation;
        Stage stage = Stage::resolved;
        std::vector<Resource> resources;
    };

    struct Service {
        OwnerToken owner;
        std::shared_ptr<ModuleAction> action;
    };

    [[nodiscard]] Instance* find_owner(OwnerToken owner);
    [[nodiscard]] const Instance* find_owner(OwnerToken owner) const;
    [[nodiscard]] Instance& require_registration_owner(OwnerToken owner);
    void add_service(OwnerToken owner, std::string name, ModuleAction action);
    void add_resource(OwnerToken owner, ResourceKind kind, ModuleAction cleanup);
    void cleanup() noexcept;
    void record(std::string_view module, LifecycleEvent event, std::string_view detail = {}) noexcept;

    std::map<std::string, ModuleDefinition, std::less<>> definitions_;
    std::vector<Instance> instances_;
    std::map<std::string, Service, std::less<>> services_;
    std::vector<TraceEntry> trace_;
    HostState state_ = HostState::idle;
};

std::span<const ModuleDefinition> linked_modules();

}
