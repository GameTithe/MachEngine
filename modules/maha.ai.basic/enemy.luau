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
    if frame.tick < frame.enemy_cooldown then
        return {state = if frame.tick < active_until then "Attack" else "Recover", attack = false}
    end
    local dx = frame.player_position.x - frame.enemy_position.x
    local dy = frame.player_position.y - frame.enemy_position.y
    local distance = dx * dx + dy * dy
    if distance > actor.detection * actor.detection then
        return {state = "Idle", attack = false}
    end
    if distance <= actor.reach * actor.reach then
        active_until = frame.tick + actor.windup + actor.active
        return {state = "Attack", attack = true}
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
