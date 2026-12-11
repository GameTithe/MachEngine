#include "engine/modules/module_host.hpp"

#include <algorithm>
#include <atomic>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace maha::modules {
namespace {

OwnerToken next_owner()
{
    static std::atomic<std::uint64_t> next{1};
    auto value = next.load(std::memory_order_relaxed);
    do {
        if (value == std::numeric_limits<std::uint64_t>::max()) {
            throw std::overflow_error("module owner token space exhausted");
        }
    } while (!next.compare_exchange_weak(value, value + 1, std::memory_order_relaxed));
    return OwnerToken{value};
}

}

std::string_view lifecycle_name(LifecycleEvent event) noexcept
{
    switch (event) {
    case LifecycleEvent::resolved: return "resolved";
    case LifecycleEvent::preparing: return "preparing";
    case LifecycleEvent::registering: return "registering";
    case LifecycleEvent::activating: return "activating";
    case LifecycleEvent::active: return "active";
    case LifecycleEvent::deactivating: return "deactivating";
    case LifecycleEvent::releasing: return "releasing";
    case LifecycleEvent::failed: return "failed";
    case LifecycleEvent::cleanup_failed: return "cleanup_failed";
    }
    return "unknown";
}

kernel::CancelToken ModuleContext::cancellation() const
{
    const auto* instance = host_.find_owner(owner_);
    return instance ? instance->cancellation.get_token() : kernel::CancelToken{};
}

void ModuleContext::service(std::string name, ModuleAction action)
{
    host_.add_service(owner_, std::move(name), std::move(action));
}

void ModuleContext::track(ResourceKind kind, ModuleAction cleanup)
{
    host_.add_resource(owner_, kind, std::move(cleanup));
}

ModuleHost::ModuleHost(std::span<const ModuleDefinition> definitions)
{
    for (const auto& definition : definitions) {
        if (definition.id.empty() || !definitions_.emplace(definition.id, definition).second) {
            throw std::invalid_argument("empty or duplicate native module ID: " + definition.id);
        }
    }
}

ModuleHost::~ModuleHost()
{
    stop();
}

bool ModuleHost::start(std::span<const std::string> activation_order)
{
    if (state_ != HostState::idle) {
        return false;
    }
    trace_.clear();
    std::vector<const ModuleDefinition*> ordered;
    ordered.reserve(activation_order.size());
    std::set<std::string_view> earlier;
    for (const auto& id : activation_order) {
        const auto definition = definitions_.find(id);
        if (definition == definitions_.end() || earlier.contains(id)) {
            record(id, LifecycleEvent::failed, "missing or duplicate static registration");
            return false;
        }
        for (const auto& dependency : definition->second.dependencies) {
            if (!earlier.contains(dependency)) {
                record(id, LifecycleEvent::failed, "dependency is not earlier in activation order: " + dependency);
                return false;
            }
        }
        earlier.insert(id);
        ordered.push_back(&definition->second);
    }

    state_ = HostState::starting;
    std::string_view current_module;
    const auto run_stage = [&](ModuleHook ModuleDefinition::*hook_member, Stage stage, LifecycleEvent event) {
        for (auto& instance : instances_) {
            current_module = instance.definition->id;
            instance.stage = stage;
            record(current_module, event);
            ModuleContext context{*this, instance.owner};
            if (const auto& hook = instance.definition->*hook_member) {
                hook(context);
            }
            if (stage == Stage::activating) {
                instance.stage = Stage::active;
                record(current_module, LifecycleEvent::active);
            }
        }
    };

    try {
        instances_.reserve(ordered.size());
        for (const auto* definition : ordered) {
            current_module = definition->id;
            instances_.push_back(Instance{definition, next_owner(), {}, Stage::resolved, {}});
            record(current_module, LifecycleEvent::resolved);
        }
        run_stage(&ModuleDefinition::prepare, Stage::prepared, LifecycleEvent::preparing);
        run_stage(&ModuleDefinition::register_services, Stage::registered, LifecycleEvent::registering);
        run_stage(&ModuleDefinition::activate, Stage::activating, LifecycleEvent::activating);
        state_ = HostState::running;
        return true;
    } catch (const std::exception& error) {
        record(current_module, LifecycleEvent::failed, error.what());
    } catch (...) {
        record(current_module, LifecycleEvent::failed, "unknown lifecycle failure");
    }
    cleanup();
    return false;
}

void ModuleHost::stop() noexcept
{
    if (state_ == HostState::running) {
        cleanup();
    }
}

bool ModuleHost::invoke(std::string_view service) const
{
    const auto entry = services_.find(service);
    return entry != services_.end() && invoke(entry->second.owner, service);
}

bool ModuleHost::invoke(OwnerToken owner, std::string_view service) const
{
    const auto entry = services_.find(service);
    const auto* instance = find_owner(owner);
    if (!instance || instance->stage != Stage::active || entry == services_.end() || entry->second.owner != owner) {
        return false;
    }
    const auto action = entry->second.action;
    (*action)();
    return true;
}

OwnerToken ModuleHost::owner_of(std::string_view module) const
{
    const auto instance = std::ranges::find_if(instances_, [&](const Instance& item) {
        return item.stage == Stage::active && item.definition->id == module;
    });
    return instance == instances_.end() ? OwnerToken{} : instance->owner;
}

std::size_t ModuleHost::resource_count(ResourceKind kind) const
{
    std::size_t count = 0;
    for (const auto& instance : instances_) {
        count += static_cast<std::size_t>(std::ranges::count(instance.resources, kind, &Resource::kind));
    }
    return count;
}

ModuleHost::Instance* ModuleHost::find_owner(OwnerToken owner)
{
    const auto instance = std::ranges::find(instances_, owner, &Instance::owner);
    return instance == instances_.end() ? nullptr : &*instance;
}

const ModuleHost::Instance* ModuleHost::find_owner(OwnerToken owner) const
{
    const auto instance = std::ranges::find(instances_, owner, &Instance::owner);
    return instance == instances_.end() ? nullptr : &*instance;
}

ModuleHost::Instance& ModuleHost::require_registration_owner(OwnerToken owner)
{
    auto* instance = find_owner(owner);
    if (!instance || instance->stage == Stage::resolved || instance->stage == Stage::stopping) {
        throw std::logic_error("registration requires a live module owner");
    }
    return *instance;
}

void ModuleHost::add_service(OwnerToken owner, std::string name, ModuleAction action)
{
    auto& instance = require_registration_owner(owner);
    if (name.empty() || !action || services_.contains(name)) {
        throw std::invalid_argument("invalid or duplicate service: " + name);
    }
    instance.resources.push_back(Resource{ResourceKind::service, [this, name] { services_.erase(name); }});
    services_.emplace(std::move(name), Service{owner, std::make_shared<ModuleAction>(std::move(action))});
}

void ModuleHost::add_resource(OwnerToken owner, ResourceKind kind, ModuleAction cleanup)
{
    auto& instance = require_registration_owner(owner);
    if (!cleanup || kind == ResourceKind::service) {
        throw std::invalid_argument("resource registration requires a cleanup action");
    }
    instance.resources.push_back(Resource{kind, std::move(cleanup)});
}

void ModuleHost::cleanup() noexcept
{
    state_ = HostState::stopping;
    for (auto it = instances_.rbegin(); it != instances_.rend(); ++it) {
        auto& instance = *it;
        const auto previous_stage = instance.stage;
        instance.stage = Stage::stopping;
        if (previous_stage == Stage::resolved) {
            continue;
        }
        const auto& id = instance.definition->id;
        const auto try_cleanup = [&](const auto& action) noexcept {
            try {
                action();
            } catch (const std::exception& error) {
                record(id, LifecycleEvent::cleanup_failed, error.what());
            } catch (...) {
                record(id, LifecycleEvent::cleanup_failed, "unknown cleanup failure");
            }
        };
        instance.cancellation.request_stop();
        ModuleContext context{*this, instance.owner};
        if (previous_stage == Stage::activating || previous_stage == Stage::active) {
            record(id, LifecycleEvent::deactivating);
            if (instance.definition->deactivate) {
                try_cleanup([&] { instance.definition->deactivate(context); });
            }
        }
        for (auto resource = instance.resources.rbegin(); resource != instance.resources.rend(); ++resource) {
            try_cleanup(resource->cleanup);
        }
        record(id, LifecycleEvent::releasing);
        if (instance.definition->release) {
            try_cleanup([&] { instance.definition->release(context); });
        }
    }
    instances_.clear();
    services_.clear();
    state_ = HostState::idle;
}

void ModuleHost::record(std::string_view module, LifecycleEvent event, std::string_view detail) noexcept
{
    try {
        trace_.push_back(TraceEntry{std::string(module), event, std::string(detail)});
    } catch (...) {
        // Keep unwinding module resources if recording a diagnostic exhausts memory.
    }
}

}
