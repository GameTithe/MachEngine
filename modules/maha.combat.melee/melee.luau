--!strict

local function combat_update(frame: CombatFrame): CombatDecision
    local start = frame.attack_tick
    if frame.health == 0 then
        return { begin_attack = false, strike = false }
    end
    if start ~= nil then
        local elapsed = frame.tick - start
        return {
            begin_attack = false,
            strike = elapsed >= frame.windup_ticks and elapsed < frame.windup_ticks + frame.active_ticks,
        }
    end
    return {
        begin_attack = frame.attack_pressed and frame.tick >= frame.cooldown_until,
        strike = false,
    }
end

return { combat_update = combat_update }
