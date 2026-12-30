#pragma once

#include "apps/player/combat_session.hpp"
#include "engine/script/runtime.hpp"
#include "modules/maha.move.character/motor.hpp"
#include "modules/maha.navigation.grid/grid.hpp"

namespace maha::modules { class ModuleHost; }
namespace maha::arena { struct Checkpoint; }

namespace maha::runtime {

struct ArenaSettings {
    kernel::Uuid enemy;
    double detection_m{8};
    double chase_speed_mps{3};
    modules::Json replays;
    bool combat_enabled{true};
    bool navigation_enabled{true};
    static ArenaSettings read(const modules::Json& request, bool use_replay = true);
};

struct RetiredArena {
    kernel::Handle actor;
    arena::Subscription subscription;
    std::size_t timers_before_stop{};
    std::size_t timers_after_stop{};
    bool callback_unsubscribed{};
};

class ArenaRound {
public:
    ArenaRound(const ArenaSettings& settings, const world::AuthoringWorld& authoring,
        movement::CharacterMotor& motor, const kernel::Uuid& player, kernel::OwnerToken controller,
        const modules::ModuleHost& host, std::span<const std::string> modules, const modules::Json& combat,
        const std::filesystem::path& project);

    std::vector<contracts::MoveIntent> before_motor();
    std::vector<combat::Event> after_motor(const std::optional<contracts::AimIntent>& aim, bool restart);
    modules::Json reject_retired(const RetiredArena& previous);
    RetiredArena retire();
    modules::Json baseline() const;
    modules::Json evidence() const;
#ifdef MAHA_DEVELOPMENT_OVERLAY
    contracts::RenderDebugOverlay debug_overlay() const;
    arena::Frame current_frame() const { return frame(false); }
    void checkpoint(arena::Checkpoint& state) const;
    void restore(const arena::Checkpoint& state);
#endif
    arena::RoundState state() const { return state_; }
    std::uint64_t tick() const { return script_->tick(); }
    bool combat_enabled() const { return combat_enabled_; }
    bool navigation_enabled() const { return navigation_enabled_; }
    const CombatSession& combat() const { return combat_; }
    CombatSession& combat() { return combat_; }

private:
    arena::Frame frame(bool restart) const;

    movement::CharacterMotor& motor_;
    kernel::Uuid player_;
    kernel::Uuid enemy_;
    kernel::Handle player_handle_;
    kernel::Handle enemy_handle_;
    kernel::OwnerToken enemy_owner_;
    CombatSession combat_;
    std::unique_ptr<navigation::Grid> navigation_;
    std::unique_ptr<script::Runtime> script_;
    arena::Subscription subscription_;
    arena::RoundState state_{arena::RoundState::playing};
    arena::EnemyState enemy_state_{arena::EnemyState::idle};
    modules::Json transitions_ = modules::Json::array();
    bool combat_enabled_;
    bool navigation_enabled_;
    bool attacking_{};
};

}
