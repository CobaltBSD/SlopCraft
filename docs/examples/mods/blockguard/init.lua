-- Block Guard: nothing but events.

local ticks, blocked = 0, 0

-- Cancellable, at the highest priority, so this runs before any other mod's break handler and they see it as
-- already cancelled unless they asked for cancelled events.
sc.on("block_break", function(e)
    if e.block == "minecraft:bedrock" or e.block == "minecraft:obsidian" then
        e.cancelled = true
        blocked = blocked + 1
        sc.chat("\194\1676[blockguard] that " .. e.block .. " stays where it is")
    end
end, { priority = "highest" })

-- The same event bus, a different event, and a use of sc.world: the place event gives the position the block
-- would land at, so "is anything next to it protected?" is six lookups.
local AROUND = { {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1} }

sc.on("block_place", function(e)
    for _, d in ipairs(AROUND) do
        if sc.world.get_block(e.x + d[1], e.y + d[2], e.z + d[3]) == "minecraft:obsidian" then
            e.cancelled = true
            blocked = blocked + 1
            sc.chat("\194\1676[blockguard] nothing gets built against obsidian")
            return
        end
    end
end, { priority = "high" })

-- Not cancellable: the player is already in the world by the time this runs.
sc.on("player_join", function(e)
    sc.chat("\194\167a[blockguard] welcome, " .. e.player)
end)

-- Cancellable, and the text can be replaced. Only on request: a message that starts with "!shout " goes out in
-- capitals (rewriting every message would be a strange thing for a mod to do to someone's chat).
sc.on("chat", function(e)
    if e.message == "quiet" then
        e.cancelled = true
        return
    end
    local rest = e.message:match("^!shout (.+)$")
    if rest then e.message = rest:upper() end
end)

sc.on("tick", function(e)
    if e.phase ~= "start" then return end
    ticks = ticks + 1
    if ticks % 200 == 0 then
        sc.log(("%d ticks, %d breaks refused"):format(ticks, blocked))
    end
end)

sc.on("ready", function() sc.log("watching") end)
