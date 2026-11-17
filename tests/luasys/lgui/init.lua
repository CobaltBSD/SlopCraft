-- lgui: a Lua mod's container for tests/test_server.c, which opens it for a player over the network (FML's OpenGui
-- on the mod channel) and drives it with a client's packets. Its slots are the mod's own (storage = "functions"):
-- a fuel slot that takes coal only, 16 at most; a plain slot; an output that is taken only when unlocked. The test
-- asks what happened through /lgui.
local store = {}            -- the container's own slots, by ordinal (1-based)
local progress = 5          -- the first window property (a furnace's cook time, say)
local presses, taken = {}, 0
local opened, closed_server, closed_client = 0, 0, 0
local client_gui
local unlocked = false

local function stack_str(s)
    if not s or (s.count or 0) <= 0 or s.item == "minecraft:air" then return "-" end
    return s.item .. "x" .. s.count
end

sc.gui.container {
    name = "box", title = "Box",
    storage = "functions",
    get = function(ctx, slot) return store[slot] end,
    set = function(ctx, slot, stack) store[slot] = stack end,
    slots = {
        { x = 56, y = 17, limit = 16, valid = function(ctx, stack) return stack.item == "minecraft:coal" end },
        { x = 56, y = 53 },
        { x = 116, y = 35, output = true, can_take = function(ctx) return unlocked end,
          on_take = function(ctx, stack) taken = taken + (stack and stack.count or 0) end },
    },
    -- detectAndSendChanges' ints: SPacketWindowProperty 0 and 1
    data = function(ctx) return { progress, 200 } end,
    -- Container.enchantItem
    on_button = function(ctx, id)
        presses[#presses + 1] = id
        progress = progress + 10 * id
        if id == 3 then unlocked = true end
        return true
    end,
    -- transferStackInSlot: the own slots into the player's (from the hotbar's end), the player's into the fuel slot
    -- first and the plain slot after it
    transfer = function(ctx, slot, own)
        if slot <= own then return { { own + 1, own + 36, true } } end
        return { { 1, 1 }, { 2, 2 } }
    end,
    on_open = function(ctx) opened = opened + 1 end,
    on_open_client = function(gui) client_gui = gui end,
    on_close = function(c) if c.player then closed_server = closed_server + 1 else closed_client = closed_client + 1 end end,
}

sc.commands.register {
    name = "lgui", permission = 0,
    run = function(ctx)
        local what = ctx.args[1]
        if what == "open" then
            return tostring(sc.gui.open("box", ctx.args[2]))
        elseif what == "store" then
            return stack_str(store[1]) .. " " .. stack_str(store[2]) .. " " .. stack_str(store[3])
        elseif what == "put" then           -- the machine made something: into the output slot
            store[3] = { item = ctx.args[2], count = tonumber(ctx.args[3]) or 1, damage = 0 }
            return "ok"
        elseif what == "progress" then
            progress = tonumber(ctx.args[2]) or progress
            return tostring(progress)
        elseif what == "client" then        -- the client's GuiContainer: its window, its synced ints
            if not client_gui then return "none" end
            return client_gui.window .. " " .. tostring(client_gui.data[1]) .. " " .. tostring(client_gui.data[2])
        elseif what == "state" then
            return opened .. " " .. closed_server .. " " .. closed_client .. " " .. table.concat(presses, ",") .. " " .. taken
        elseif what == "close" then
            sc.gui.close(ctx.args[2])
            return "ok"
        end
        return "?"
    end,
}
