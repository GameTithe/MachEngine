#include "engine/modules/module_host.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

using namespace maha::modules;

void require(bool ok, std::string_view explanation)
{
    if (!ok) {
        throw std::runtime_error(std::string(explanation));
    }
}

bool has_event(const ModuleHost& host, std::string_view module, LifecycleEvent event)
{
    return std::ranges::any_of(host.trace(), [&](const auto& item) {
        return item.module == module && item.event == event;
    });
}

void test_static_registration()
{
    const auto registry = linked_modules();
    require(registry.size() == 1 && registry.front().id == "maha.foundation.lifecycle", "wrong linked registry");
    const std::array<std::string, 1> order{"maha.foundation.lifecycle"};
    ModuleHost host{registry};
    require(!host.invoke("foundation.lifecycle"), "unstarted service was callable");
    require(host.start(order), "generated module failed to start");
    require(has_event(host, order.front(), LifecycleEvent::resolved), "missing resolve trace");
    require(has_event(host, order.front(), LifecycleEvent::active), "missing activation trace");
    require(host.invoke("foundation.lifecycle"), "linked service could not be called");
    const auto owner = host.owner_of(order.front());
    require(static_cast<bool>(owner), "missing service owner");
    host.stop();
    require(has_event(host, order.front(), LifecycleEvent::releasing), "missing release trace");
    require(!host.invoke(owner, "foundation.lifecycle"), "released module remained callable");
}

enum class FailureStage { none, prepare, registration, activation };

void test_failure_recovery()
{
    auto failure = FailureStage::prepare;
    bool throw_in_cleanup = false;
    int live_assets = 0;
    int live_jobs = 0;
    int live_subscriptions = 0;
    int calls = 0;
    std::vector<std::string> released;
    maha::kernel::CancelToken job_cancellation;

    const auto fail_at = [&](FailureStage stage) {
        if (failure == stage) {
            throw std::runtime_error("injected lifecycle failure");
        }
    };
    const std::array definitions{
        ModuleDefinition{
            .id = "test.provider",
            .dependencies = {},
            .prepare = [&](ModuleContext& context) {
                ++live_assets;
                context.track(ResourceKind::asset, [&] { --live_assets; });
            },
            .register_services = [&](ModuleContext& context) {
                context.service("test.service", [&] { ++calls; });
            },
            .activate = {},
            .deactivate = {},
            .release = [&](ModuleContext&) { released.push_back("test.provider"); },
        },
        ModuleDefinition{
            .id = "test.consumer",
            .dependencies = {"test.provider"},
            .prepare = [&](ModuleContext& context) {
                ++live_jobs;
                job_cancellation = context.cancellation();
                context.track(ResourceKind::job, [&] { --live_jobs; });
                fail_at(FailureStage::prepare);
            },
            .register_services = [&](ModuleContext& context) {
                ++live_subscriptions;
                context.track(ResourceKind::subscription, [&] {
                    --live_subscriptions;
                    if (throw_in_cleanup) {
                        throw std::runtime_error("injected cleanup failure");
                    }
                });
                fail_at(FailureStage::registration);
            },
            .activate = [&](ModuleContext&) { fail_at(FailureStage::activation); },
            .deactivate = {},
            .release = [&](ModuleContext&) { released.push_back("test.consumer"); },
        },
    };
    const std::array<std::string, 2> order{"test.provider", "test.consumer"};
    const std::array<std::string, 2> reversed{"test.consumer", "test.provider"};
    const std::vector<std::string> expected_release{"test.consumer", "test.provider"};
    ModuleHost host{definitions};

    require(!host.start(reversed), "invalid dependency order accepted");
    require(released.empty() && live_assets == 0, "invalid order changed runtime state");
    for (const auto stage : {FailureStage::prepare, FailureStage::registration, FailureStage::activation}) {
        failure = stage;
        throw_in_cleanup = stage == FailureStage::activation;
        released.clear();
        require(!host.start(order), "injected failure started module host");
        require(has_event(host, "test.consumer", LifecycleEvent::failed), "failure trace is missing consumer");
        require(released == expected_release, "rollback did not release in reverse dependency order");
        require(live_assets == 0 && live_jobs == 0 && live_subscriptions == 0, "rollback leaked resources");
        require(job_cancellation.stop_requested(), "rollback left job cancellation open");
        require(!host.invoke("test.service"), "provider remained callable after rollback");
        require((stage == FailureStage::activation) == has_event(host, "test.provider", LifecycleEvent::activating),
                "activation began at the wrong stage");
        if (throw_in_cleanup) {
            require(has_event(host, "test.consumer", LifecycleEvent::cleanup_failed), "cleanup failure unreported");
        }
    }

    failure = FailureStage::none;
    throw_in_cleanup = false;
    OwnerToken previous_owner{};
    for (int run = 0; run < 20; ++run) {
        released.clear();
        require(host.start(order), "valid restart after rollback failed");
        require(host.resource_count(ResourceKind::service) == 1 &&
                host.resource_count(ResourceKind::subscription) == 1, "registration counts did not recover");
        require(!host.invoke(previous_owner, "test.service"), "stale callback reached a new module instance");
        previous_owner = host.owner_of("test.provider");
        require(host.invoke(previous_owner, "test.service"), "active callback was rejected");
        host.stop();
        require(released == expected_release, "normal stop did not release in reverse dependency order");
        require(live_assets == 0 && live_jobs == 0 && live_subscriptions == 0, "normal stop leaked resources");
        require(host.resource_count(ResourceKind::service) == 0 &&
                host.resource_count(ResourceKind::subscription) == 0, "registry failed to return to baseline");
        require(job_cancellation.stop_requested(), "normal stop left job cancellation open");
        require(!host.invoke(previous_owner, "test.service"), "callback invoked after stop");
    }
    require(calls == 20, "service invocation count does not match successful runs");
}

}

int main()
{
    try {
        test_static_registration();
        test_failure_recovery();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
