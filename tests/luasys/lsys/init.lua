-- tests/luasys/lsys: the mod tests/test_luasys.c loads. Each system of mod_lua_sys.c is used here the way a mod uses
-- it; the C side drives the engine and checks what happened. A command (/lsys <what>) runs the parts that need a
-- world, and answers with what it saw.

-- colour handlers: a fixed colour per tint, the biome's grass at a position, an item's per damage value
sc.blocks.register { name = "tinted", material = "rock", hardness = 1 }
sc.blocks.register { name = "painted", material = "rock", hardness = 1 }
sc.items.register { name = "dye", subtypes = true }
sc.colors.block("tinted", function(state, ctx, tint)
    if tint == 0 then return 0x123456 elseif tint == 1 then return "grass" end
    return -1
end)
sc.colors.block("painted", function(state, ctx, tint)
    if not ctx then return 0x010101 end
    return ctx.x * 65536 + ctx.z
end, { positional = true })
sc.colors.item("dye", function(stack, tint) return tint == 0 and 0x100000 + stack.damage or -1 end, { damages = {0, 3} })

-- data fixers: version 3, a chunk fix at 2 and an entity fix at 3, and a walker into the mod's tile entity's items
local FIXES = sc.datafixers.init(3)
FIXES:register_fix("chunk", 2, function(tag, version)
    local level = tag:compound("Level")
    level:set("LsysFixed", (level:get("LsysFixed") or 0) + 1)
    level:set("LsysFrom", version)
end)
FIXES:register_fix("entity", 3, function(tag)
    if tag:get("id") == "minecraft:pig" then tag:set("LsysPig", 1, "byte") end
end)
FIXES:register_fix("item_instance", 1, function(tag)
    if tag:get("id") == "lsys:old_dye" then tag:set("id", "lsys:dye") end
end)
sc.datafixers.register_walker("block_entity", function(tag)
    if tag:get("id") == "lsys:crate" then
        local items = tag:get("Items")
        for i = 1, items and #items or 0 do sc.datafixers.process("item_instance", items[i]) end
    end
end)
assert(not pcall(FIXES.register_fix, FIXES, "chunk", 4, function() end), "a fix past the mod's version is refused")
assert(not pcall(sc.datafixers.init, 4), "a second init is refused")

-- a registry of the mod's own
local SPELLS = sc.registries.create {
    name = "spells", max_id = 63, default = "none",
    on_add = function(spell, id) spell.added = (spell.added or 0) + 1 end,
}
SPELLS:register("none", { power = 0 })
SPELLS:register("a", { power = 1 })
SPELLS:register("b", { power = 2 })
SPELLS:register("c", { power = 3 })
assert(SPELLS:get_id("a") == 1 and SPELLS:get("b").power == 2 and SPELLS:get("nothing").power == 0, "registry lookups")
assert(not pcall(SPELLS.register, SPELLS, "a", {}), "a name registered twice is refused")
assert(sc.registries.get("lsys:spells") == SPELLS, "sc.registries.get")

-- loot: a function and a condition of the mod's own, its table, and LootTableLoadEvent's pool editing
sc.loot.register_function("double", function(stack, random, ctx, json)
    stack.count = stack.count * (json.factor or 2)
    return stack
end)
sc.loot.register_condition("never", { test = function(random, ctx, json) return false end,
                                      validate = function(json) return json.really == true end })
assert(sc.loot.register("chests/vault") == "lsys:chests/vault", "LootTableList.register")
do
    local t = sc.loot.table('{"pools":[{"rolls":1,"entries":[{"type":"item","name":"minecraft:stone"},{"type":"item","name":"minecraft:stone"}]},{"rolls":2,"entries":[{"type":"empty"}]}]}')
    local names = t:pools()
    assert(names[1] == "main" and names[2] == "pool1", "Forge's pool names")
    assert(t:pool("main"):entry("minecraft:stone") and t:pool("main"):entry("minecraft:stone#0"), "Forge's entry names")
    t:pool("main"):remove_entry("minecraft:stone#0")
    t:add_pool({ name = "lsys_extra", rolls = 1, entries = {{ type = "item", name = "minecraft:diamond" }} })
    t:remove_pool("pool1")
    local back = sc.json.decode(t:json())
    assert(#back.pools == 2 and back.pools[2].name == "lsys_extra" and #back.pools[1].entries == 1, "the edited table")
end
sc.on("loot_table_load", function(e)
    if e.name == "minecraft:gameplay/fishing/junk" then
        local t = sc.loot.table(e.json, e.name)
        t:add_pool({ name = "lsys_fish", rolls = 1, entries = {{ type = "item", name = "minecraft:emerald" }} })
        e.json = t:json()
    end
end)

-- capabilities on chunks
sc.capabilities.register { name = "charge", default = { v = 0 }, chunks = true }

-- chunk loading
local loaded_back = {}
sc.chunks.set_callback {
    ordered = function(tickets, dim, max)
        local keep = {}
        for _, t in ipairs(tickets) do if t:mod_data().keep then keep[#keep + 1] = t end end
        return keep
    end,
    loaded = function(tickets, dim)
        for _, t in ipairs(tickets) do
            local d = t:mod_data()
            t:force(d.cx, d.cz)
            loaded_back[#loaded_back + 1] = d.cx .. "," .. d.cz
        end
    end,
}

-- seventy dimensions: past the engine's old 64
DIMS = {}
for i = 1, 70 do
    DIMS[i] = sc.dimensions.register { name = "flat" .. i, generator = "flat" }
end

-- a machine's container: three slots over its tile's inventory, a progress value synced, a button, a text field
sc.blocks.register { name = "machine", material = "iron", hardness = 1 }
sc.tiles.register { id = "machine", blocks = { "lsys:machine" }, inventory = { size = 3 } }
local last_text
sc.gui.container {
    name = "machine", title = "Machine", background = "lsys:textures/gui/machine.png",
    slots = {
        { x = 56, y = 17, valid = function(ctx, stack) return stack.item == "minecraft:coal" end },
        { x = 56, y = 53 },
        { x = 116, y = 35, output = true },
    },
    data = function(ctx) return { ctx.data.progress or 7, 200 } end,
    buttons = { { id = 3, x = 120, y = 60, w = 40, h = 20, text = "Go" } },
    on_button = function(ctx, id) ctx.data.progress = (ctx.data.progress or 7) + id; return true end,
    fields = { { id = 1, x = 10, y = 70, w = 60, h = 12, max = 4 } },
    on_text = function(gui, id, text) last_text = text end,
    transfer = function(ctx, slot, own)
        if slot <= own then return { { own + 1, own + 36, true } } end
        return { { 1, 1 } }
    end,
    draw = function(gui, draw) draw:rect(gui.left + 79, gui.top + 34, (gui.data[1] or 0) % 24, 16, 0xFF00FF00) end,
}
sc.gui.screen { name = "notes", draw = function(gui, draw) draw:text("notes", 10, 10) end }
assert(not pcall(sc.gui.container, { name = "machine", slots = {} }), "a second container of the name is refused")

local ticket
sc.commands.register {
    name = "lsys", permission = 0,
    run = function(ctx)
        local what = ctx.args[1]
        if what == "ticket" then
            ticket = sc.chunks.request_ticket(0)
            ticket:mod_data().cx, ticket:mod_data().cz, ticket:mod_data().keep = 5, 5, true
            ticket:force(5, 5)
            ticket:force(6, 6)
            local other = sc.chunks.request_ticket(0)
            other:mod_data().cx, other:mod_data().cz = 9, 9   -- not kept by the ordered callback
            other:force(9, 9)
            return #sc.chunks.forced(0) .. " " .. sc.chunks.available(0) .. " " .. sc.chunks.max_chunks()
        elseif what == "release" then
            ticket:release()
            return #sc.chunks.forced(0)
        elseif what == "loaded" then
            return table.concat(loaded_back, ";")
        elseif what == "fake" then
            local fp = sc.fake_players.get(0, { name = "[lsys]" })
            assert(fp == sc.fake_players.get(0, { name = "[lsys]" }) or fp:uuid() == sc.fake_players.get(0, { name = "[lsys]" }):uuid())
            fp:set_position(2.5, 5, 2.5, 0, 90)
            fp:set_item("minecraft:dirt@0")
            local placed = fp:use_on(2, 3, 2, "up")
            local broke = fp:break_block(2, 4, 2)
            return tostring(placed) .. " " .. tostring(broke) .. " " .. fp:name() .. " " .. sc.fake_players.minecraft(0):name()
        elseif what == "charge" then
            local c = sc.capabilities.get("lsys:charge", "chunk", tonumber(ctx.args[2]), tonumber(ctx.args[3]), 0)
            if ctx.args[4] then c.v = tonumber(ctx.args[4]) end
            return tostring(c.v)
        elseif what == "spells" then
            return SPELLS:get_id("a") .. " " .. SPELLS:get_id("b") .. " " .. SPELLS:get_id("c") .. " " .. SPELLS:get("a").added
        elseif what == "text" then
            return tostring(last_text)
        elseif what == "dims" then
            return DIMS[1] .. " " .. DIMS[70]
        end
        return "?"
    end,
}
