--!strict

local round: RoundState = "Playing"

local function heartbeat()
    maha.after(60, "heartbeat")
end

local function round_update(frame: ArenaFrame): RoundState
    if round == "Playing" then
        if frame.player_health == 0 then
            round = "Lost"
        elseif frame.enemy_health == 0 then
            round = "Won"
        end
    elseif frame.restart_requested then
        round = "Restarting"
    end
    return round
end

return {
    start = heartbeat,
    heartbeat = heartbeat,
    round_update = round_update,
    state_version = 1,
    export_state = function(): RoundState return round end,
    restore_state = function(value: RoundState) round = value end,
}
