--!strict

local actor = require("arena_actor")
local enemy = maha.entity(actor.enemy)
local active_until = 0

local function enemy_update(frame: ArenaFrame): EnemyDecision
    if frame.enemy_health == 0 then
        return {state = "Dead", attack = false}
    end
    if frame.player_health == 0 then
        return {state = "Idle", attack = false}
    end
    if not actor.combat_enabled then
        active_until = 0
    elseif frame.tick < frame.enemy_cooldown then
        return {state = if frame.tick < active_until then "Attack" else "Recover", attack = false}
    end
    local dx = frame.player_position.x - frame.enemy_position.x
    local dy = frame.player_position.y - frame.enemy_position.y
    local distance = dx * dx + dy * dy
    if distance > actor.detection * actor.detection then
        return {state = "Idle", attack = false}
    end
    if distance <= actor.reach * actor.reach then
        if not actor.combat_enabled then
            return {state = "Idle", attack = false}
        end
        active_until = frame.tick + actor.windup + actor.active
        return {state = "Attack", attack = true}
    end
    if not actor.navigation_enabled then
        return {state = "Idle", attack = false}
    end
    ctx.navigation.moveToward(enemy, frame.player_position, actor.speed)
    return {state = "Chase", attack = false}
end

return {
    enemy_update = enemy_update,
    state_version = 1,
    export_state = function(): number return active_until end,
    restore_state = function(value: number) active_until = value end,
}
