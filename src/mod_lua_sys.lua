-- mod_lua_sys.lua - the Lua half of mod_lua_sys.c: Forge's systems past its registries and events, as the sc.* API a
-- Lua mod calls. Compiled into the client (tools/gen/lua2inc.sh makes mod_lua_sys_lua.inc of it) and run once, with
-- S (the engine's primitives, __sys) and sc, when the Lua state opens; what it returns is the engine's way in (G),
-- called by mod_lua_sys.c under the bus lock. A mod's own function is always called through S.call, so its errors
-- are its own (mod_lua.c's boundary) and never this file's.
local S, sc = ...
local G = {}
local bit = bit

local function mod_of() return S.cur_mod() end
local function full(name)
    if type(name) ~= "string" or name == "" then error("a name expected", 3) end
    if name:find(":", 1, true) then return name end
    return mod_of() .. ":" .. name
end
local function need_loading(what)
    if not S.loading() then error(what .. " is only possible while the mod loads (Forge's registries are frozen after)", 3) end
end
local function call(mod, dim, fn, ...) return S.call(mod, dim, fn, ...) end
local function copy(t)
    if type(t) ~= "table" then return t end
    local r = {}
    for k, v in pairs(t) do r[k] = copy(v) end
    return r
end
local function sorted_keys(t)
    local r = {}
    for k in pairs(t) do r[#r + 1] = k end
    table.sort(r, function(a, b) return tostring(a) < tostring(b) end)
    return r
end
local function cur_dim()
    local d = S.cur_world()
    return d or 0
end

-- sc.random(seed | hi, lo): a java.util.Random of the mod's own, new Random(seed) - a seed past 2^53 given whole as
-- its halves (hi signed, lo the unsigned low 32 bits), as sc.world.seed and random:long_parts give them
function sc.random(a, b) return S.random(a, b) end

-- what other parts of this file want told: lifecycle phases, worlds, bus events
local listeners = {lifecycle = {}, world = {}, bus = {}}
local function on(kind, fn) listeners[kind][#listeners[kind] + 1] = fn end
function G.lifecycle(phase) for _, fn in ipairs(listeners.lifecycle) do fn(phase) end end
function G.world_event(dim, op) for _, fn in ipairs(listeners.world) do fn(dim, op) end end
function G.bus(name, arg) for _, fn in ipairs(listeners.bus) do fn(name, arg) end end

------------------------------------------------------------------------------------------------------------------------
-- colours: Forge's BlockColors.registerBlockColorHandler / ItemColors.registerItemColorHandler
------------------------------------------------------------------------------------------------------------------------
local block_colors, item_colors = {}, {}
local BIOME = {grass = 0x01000001, foliage = 0x01000002, water = 0x01000003}   -- BiomeColorHelper's, at the position

local function color_value(v, biome_ok)
    if type(v) == "string" and biome_ok then return BIOME[v] or -1 end
    if type(v) ~= "number" or v == -1 then return -1 end
    return bit.band(v, 0xFFFFFF)
end

sc.colors = {}
-- sc.colors.block(blocks, fn(state, ctx, tint) [, {positional = false}]): IBlockColor.colorMultiplier, asked as
-- BlockModelRenderer asks it - ctx {x, y, z, dimension, biome}, each tinted block of the client's world when its
-- chunk arrives and again whenever a change makes Forge rebuild its render chunk - and once per state with ctx nil
-- when the models are baked (the answer for an item or wherever no world is at hand, as a Forge handler is asked with
-- no world). positional = false says the colour is the state's alone: the bake-time answer then stands everywhere.
-- A colour, -1 or nil for none, or "grass" / "foliage" / "water" for the biome's own there.
function sc.colors.block(blocks, fn, opts)
    need_loading("sc.colors.block")
    if type(blocks) == "string" then blocks = {blocks} end
    if type(fn) ~= "function" then error("sc.colors.block: a function(state, ctx, tint) expected", 2) end
    for _, b in ipairs(blocks) do
        block_colors[full(b)] = {fn = fn, mod = mod_of(), positional = not (opts and opts.positional == false)}
    end
    S.colors_hook()
end
-- sc.colors.item(items, fn(stack, tint) [, {damages = {...}}]): IItemColor.colorMultiplier, asked with the whole stack
-- (its tag too) each time one is drawn, as RenderItem asks; per damage value at bake time as well (`damages`, or
-- 0..15 for an item with subtypes), for what knows only the item and its damage
function sc.colors.item(items, fn, opts)
    need_loading("sc.colors.item")
    if type(items) == "string" then items = {items} end
    if type(fn) ~= "function" then error("sc.colors.item: a function(stack, tint) expected", 2) end
    for _, i in ipairs(items) do item_colors[full(i)] = {fn = fn, mod = mod_of(), damages = opts and opts.damages} end
    S.colors_hook()
end

-- BlockColors.colorMultiplier(state, nil, nil, tint) and ItemColors.colorMultiplier(new ItemStack(item, 1, damage),
-- tint) as the client has them - vanilla's handlers, or the mod's that replaced one: a colour, -1 for none
function sc.colors.block_multiplier(block, meta, tint) return S.color_of(0, full(block), meta or 0, tint or 0) end
function sc.colors.item_multiplier(item, damage, tint) return S.color_of(1, full(item), damage or 0, tint or 0) end

function G.colors_bake()
    for _, name in ipairs(sorted_keys(block_colors)) do
        local h = block_colors[name]
        local id, states = S.block_states(name)
        if id then
            S.color_handler(0, id)   -- the block's handler now, vanilla's own replaced (BlockColors' map)
            for _, st in ipairs(states) do
                for tint = 0, 3 do
                    local ok, c = call(h.mod, nil, h.fn, st.state, nil, tint)
                    if not ok then break end
                    c = color_value(c, true)
                    if c ~= -1 then S.tint_block(id, st.meta, tint, c) end
                end
            end
            if h.positional then S.positional(id) end
        else
            S.warn("sc.colors.block: no block " .. name)
        end
    end
    for _, name in ipairs(sorted_keys(item_colors)) do
        local h = item_colors[name]
        local id, subtypes = S.item_info(name)
        if id then
            S.color_handler(1, id)   -- the item's handler now, vanilla's own replaced (ItemColors' map)
            local damages = h.damages
            if not damages then
                damages = {0}
                if subtypes then for d = 1, 15 do damages[#damages + 1] = d end end
            end
            for _, d in ipairs(damages) do
                for tint = 0, 3 do
                    local ok, c = call(h.mod, nil, h.fn, {item = name, count = 1, damage = d}, tint)
                    if not ok then break end
                    c = color_value(c, false)
                    if c ~= -1 then S.tint_item(id, d, tint, c) end
                end
            end
            S.item_stack_colors(id)
        else
            S.warn("sc.colors.item: no item " .. name)
        end
    end
end

-- a stack being drawn (mod_lua_sys.c item_stack_color): its handler's colour for the tint, -1 for none
function G.colors_item_stack(stack, tint)
    local h = item_colors[stack.item]
    if not h then return -1 end
    local ok, c = call(h.mod, nil, h.fn, stack, tint)
    if not ok then return -1 end
    return color_value(c, false)
end

function G.colors_resolve(name, state, ctx)
    local h = block_colors[name]
    if not h then return end
    local t = {-1, -1, -1, -1}
    for tint = 0, 3 do
        local ok, c = call(h.mod, ctx.dimension, h.fn, state, ctx, tint)
        if not ok then break end
        t[tint + 1] = color_value(c, true)
    end
    return t[1], t[2], t[3], t[4]
end

------------------------------------------------------------------------------------------------------------------------
-- capabilities on chunks: sc.capabilities.get(name, "chunk", cx, cz [, dim]), Forge's ICapabilityProvider of a Chunk
------------------------------------------------------------------------------------------------------------------------
local cap_defs, chunk_caps, unloading = {}, {}, {}
do
    local caps = sc.capabilities
    local orig_register, orig_get, orig_has, orig_remove = caps.register, caps.get, caps.has, caps.remove

    local function chunk_args(...)
        local cx, cz, dim = ...
        if type(cx) ~= "number" or type(cz) ~= "number" then error("a chunk is cx, cz [, dimension]", 3) end
        dim = dim or cur_dim()
        return math.floor(cx), math.floor(cz), dim, dim .. ":" .. math.floor(cx) .. ":" .. math.floor(cz)
    end

    caps.register = function(t)
        local name = orig_register(t)
        if type(t) == "table" and type(name) == "string" then
            cap_defs[name] = {default = t.default, persist = t.persist ~= false, mod = mod_of(), chunks = t.chunks and true or false}
            chunk_caps[name] = {}
            if t.chunks then S.chunk_caps_listen() end
        end
        return name
    end
    caps.get = function(name, kind, ...)
        if kind ~= "chunk" then return orig_get(name, kind, ...) end
        local def = cap_defs[name]
        if not def then error("no capability \"" .. tostring(name) .. "\"", 2) end
        local cx, cz, dim, key = chunk_args(...)
        S.chunk_caps_listen()
        local t = chunk_caps[name][key]
        if t == nil then
            if type(def.default) == "function" then t = def.default("chunk", {x = cx, z = cz, dimension = dim})
            elseif type(def.default) == "table" then t = copy(def.default) end
            if type(t) ~= "table" then t = {} end
            chunk_caps[name][key] = t
        end
        return t
    end
    caps.has = function(name, kind, ...)
        if kind ~= "chunk" then return orig_has(name, kind, ...) end
        local def = cap_defs[name]
        if not def then return false end
        local _, _, _, key = chunk_args(...)
        return def.chunks or chunk_caps[name][key] ~= nil
    end
    caps.remove = function(name, kind, ...)
        if kind ~= "chunk" then return orig_remove(name, kind, ...) end
        local _, _, _, key = chunk_args(...)
        if chunk_caps[name] then chunk_caps[name][key] = nil end
    end
end

-- ChunkDataEvent.Load: the chunk's ForgeCaps, each capability's under its name
function G.chunk_caps_load(dim, cx, cz, caps)
    local key = dim .. ":" .. cx .. ":" .. cz
    unloading[key] = nil
    for name, data in pairs(caps) do
        if chunk_caps[name] and cap_defs[name].persist and type(data) == "table" then chunk_caps[name][key] = data end
    end
end
-- ChunkDataEvent.Save: what goes into ForgeCaps; a chunk being unloaded forgets its capabilities once written
function G.chunk_caps_save(dim, cx, cz)
    local key = dim .. ":" .. cx .. ":" .. cz
    local out
    for name, per in pairs(chunk_caps) do
        local d = per[key]
        if d ~= nil and cap_defs[name].persist then out = out or {}; out[name] = d end
    end
    if unloading[key] then
        for _, per in pairs(chunk_caps) do per[key] = nil end
        unloading[key] = nil
    end
    return out
end
function G.chunk_caps_unload(dim, cx, cz) unloading[dim .. ":" .. cx .. ":" .. cz] = true end
on("world", function(dim, op)
    if op ~= "unload" then return end
    local prefix = dim .. ":"
    for _, per in pairs(chunk_caps) do
        for key in pairs(per) do if key:sub(1, #prefix) == prefix then per[key] = nil end end
    end
end)

------------------------------------------------------------------------------------------------------------------------
-- chunk loading: ForgeChunkManager
------------------------------------------------------------------------------------------------------------------------
local CM = {tickets = {}, forced = {}, callbacks = {}, player_count = {}, warned = {}, used = false}
local Ticket = {}
Ticket.__index = Ticket
local TYPES = {normal = 0, entity = 1}
local TYPE_NAMES = {[0] = "normal", [1] = "entity"}

local function cm_config()
    if CM.cfg then return CM.cfg end
    local c = {enabled = true, max_tickets = 200, max_chunks = 25, player_tickets = 500, mods = {}}
    local ok, f = pcall(sc.config.open, "forgeChunkLoading.cfg")
    if ok and f then
        c.file = f
        c.enabled = f:get("defaults", "enabled", true, "Are mod overrides enabled?")
        c.max_chunks = f:get("defaults", "maximumChunksPerTicket", 25,
            "The default maximum number of chunks a mod can force, per ticket, \nfor a mod without an override. This is the maximum number of chunks a single ticket can force.")
        c.max_tickets = f:get("defaults", "maximumTicketCount", 200,
            "The default maximum ticket count for a mod which does not have an override\nin this file. This is the number of chunk loading requests a mod is allowed to make.")
        c.player_tickets = f:get("defaults", "playerTicketCount", 500,
            "The number of tickets a player can be assigned instead of a mod. This is shared across all mods and it is up to the mods to use it.")
        f:get("defaults", "dormantChunkCacheSize", 0,
            "Unloaded chunks can first be kept in a dormant cache for quicker\nloading times. Specify the size (in chunks) of that cache here")
        f:get("defaults", "asyncChunkLoading", true,
            "Load chunks asynchronously for players, reducing load on the server thread.\nCan be disabled to help troubleshoot chunk loading issues.")
        f:get("forge", "maximumTicketCount", 200, "Maximum ticket count for the mod. Zero disables chunkloading capabilities.")
        f:get("forge", "maximumChunksPerTicket", 25, "Maximum chunks per ticket for the mod.")
        -- loadConfiguration: a category of a mod's id overrides the defaults for it
        for _, m in ipairs(S.mods()) do
            if f:has(m, "maximumTicketCount") or f:has(m, "maximumChunksPerTicket") then
                c.mods[m] = {f:get(m, "maximumTicketCount", 200), f:get(m, "maximumChunksPerTicket", 25)}
            end
        end
        if f:has_changed() then f:save() end
    end
    CM.cfg = c
    return c
end
local function max_tickets(mod)
    local c = cm_config()
    return c.enabled and c.mods[mod] and c.mods[mod][1] or c.max_tickets
end
local function max_chunks(mod)
    local c = cm_config()
    return c.enabled and c.mods[mod] and c.mods[mod][2] or c.max_chunks
end

local function forced_add(dim, cx, cz, t)
    local key = cx .. "," .. cz
    local f = CM.forced[dim] or {}
    CM.forced[dim] = f
    local e = f[key]
    if not e then e = {x = cx, z = cz, tickets = {}}; f[key] = e; f[#f + 1] = key end
    for _, o in ipairs(e.tickets) do if o == t then return end end
    e.tickets[#e.tickets + 1] = t
    if #e.tickets == 1 then S.force(dim, cx, cz, true) end
end
local function forced_remove(dim, cx, cz, t)
    local f = CM.forced[dim]
    local key = cx .. "," .. cz
    local e = f and f[key]
    if not e then return end
    for i, o in ipairs(e.tickets) do if o == t then table.remove(e.tickets, i); break end end
    if #e.tickets == 0 then
        f[key] = nil
        for i, k in ipairs(f) do if k == key then table.remove(f, i); break end end
        S.force(dim, cx, cz, false)
    end
end

local function new_ticket(mod, ttype, dim, player)
    return setmetatable({mod = mod, ttype = ttype, dim = dim, player = player, data = {}, list = {},
                         max_depth = max_chunks(mod)}, Ticket)
end
local function ticket_live(t)
    local l = CM.tickets[t.dim]
    if not l then return false end
    for _, o in ipairs(l) do if o == t then return true end end
    return false
end

function Ticket:force(cx, cz)
    if type(cx) ~= "number" or type(cz) ~= "number" then error("ticket:force(cx, cz)", 2) end
    cx, cz = math.floor(cx), math.floor(cz)
    if self.ttype == 1 and not self.entity then
        error("Attempted to use an entity ticket to force a chunk, without an entity", 2)
    end
    if not ticket_live(self) then
        S.warn("The mod " .. self.mod .. " attempted to force load a chunk with an invalid ticket. This is not permitted.")
        return
    end
    local have = false
    for _, c in ipairs(self.list) do if c[1] == cx and c[2] == cz then have = true; break end end
    if not have then self.list[#self.list + 1] = {cx, cz} end
    S.ticket_event(self, self.dim, cx, cz, true)   -- ForceChunkEvent ([luagui] mod_lua.c)
    forced_add(self.dim, cx, cz, self)
    if self.max_depth > 0 and #self.list > self.max_depth then
        local first = self.list[1]
        self:unforce(first[1], first[2])
    end
end
function Ticket:unforce(cx, cz)
    cx, cz = math.floor(cx), math.floor(cz)
    for i, c in ipairs(self.list) do if c[1] == cx and c[2] == cz then table.remove(self.list, i); break end end
    S.ticket_event(self, self.dim, cx, cz, false)   -- UnforceChunkEvent ([luagui] mod_lua.c)
    forced_remove(self.dim, cx, cz, self)
end
function Ticket:reorder(cx, cz)
    for i, c in ipairs(self.list) do
        if c[1] == cx and c[2] == cz then table.remove(self.list, i); self.list[#self.list + 1] = c; return end
    end
end
function Ticket:chunks()
    local r = {}
    for i, c in ipairs(self.list) do r[i] = {x = c[1], z = c[2]} end
    return r
end
function Ticket:release()
    if not ticket_live(self) then return end
    for i = #self.list, 1, -1 do local c = self.list[i]; self:unforce(c[1], c[2]) end
    local l = CM.tickets[self.dim]
    for i, o in ipairs(l) do if o == self then table.remove(l, i); break end end
    if self.player then CM.player_count[self.player] = (CM.player_count[self.player] or 1) - 1 end
end
function Ticket:set_depth(depth)
    local max = max_chunks(self.mod)
    if depth > max or (depth <= 0 and max > 0) then
        S.warn(string.format("The mod %s tried to modify the chunk ticket depth to: %d, its allowed maximum is: %d", self.mod, depth, max))
    else
        self.max_depth = depth
    end
end
function Ticket:depth() return self.max_depth end
function Ticket:max_depth_allowed() return max_chunks(self.mod) end
function Ticket:bind_entity(id)
    if self.ttype ~= 1 then error("You cannot bind an entity to a normal ticket", 2) end
    local uuid, ecx, ecz = S.entity_info(self.dim, id)
    if not uuid then error("no entity " .. tostring(id) .. " in dimension " .. self.dim, 2) end
    self.entity, self.uuid, self.ecx, self.ecz = id, uuid, ecx, ecz
end
function Ticket:get_entity() return self.entity end
function Ticket:type() return TYPE_NAMES[self.ttype] end
function Ticket:mod_id() return self.mod end
function Ticket:dimension() return self.dim end
function Ticket:is_player_ticket() return self.player ~= nil end
function Ticket:player_name() return self.player end
function Ticket:mod_data() return self.data end

local function server_dim(dim, what)
    dim = dim or cur_dim()
    local _, remote = S.cur_world()
    if remote and dim == cur_dim() then error(what .. " is the server's (World.isRemote is true here)", 3) end
    if not S.world_loaded(dim) then error("dimension " .. tostring(dim) .. " is not loaded on the server", 3) end
    if not CM.tickets[dim] then CM.tickets[dim] = {} end
    return dim
end
local function count_of(dim, mod)
    local n = 0
    for _, t in ipairs(CM.tickets[dim] or {}) do if t.mod == mod and not t.player then n = n + 1 end end
    return n
end

sc.chunks = {}
-- setForcedChunkLoadingCallback: fn(tickets, dim) (LoadingCallback.ticketsLoaded) or {loaded = fn, ordered =
-- fn(tickets, dim, max) -> tickets (OrderedLoadingCallback), player_ordered = fn(by_player, dim) -> by_player}
function sc.chunks.set_callback(cb)
    local mod = mod_of()
    if type(cb) == "function" then cb = {loaded = cb} end
    if type(cb) ~= "table" or type(cb.loaded) ~= "function" then error("sc.chunks.set_callback: a function(tickets, dim) expected", 2) end
    CM.callbacks[mod] = cb
    CM.used = true
    cm_config()
end
function sc.chunks.request_ticket(dim, ttype)
    local mod = mod_of()
    if not CM.callbacks[mod] then
        error("Invalid ticket request: the mod " .. mod .. " has attempted to request a ticket without a listener in place", 2)
    end
    dim = server_dim(dim, "sc.chunks.request_ticket")
    local tt = TYPES[ttype or "normal"]
    if not tt then error("a ticket is \"normal\" or \"entity\"", 2) end
    local allowed = max_tickets(mod)
    if count_of(dim, mod) >= allowed then
        if not CM.warned[mod] then
            S.log(string.format("The mod %s has attempted to allocate a chunkloading ticket beyond it's currently allocated maximum: %d", mod, allowed))
            CM.warned[mod] = true
        end
        return nil
    end
    local t = new_ticket(mod, tt, dim, nil)
    table.insert(CM.tickets[dim], t)
    return t
end
function sc.chunks.request_player_ticket(player, dim, ttype)
    local mod = mod_of()
    dim = server_dim(dim, "sc.chunks.request_player_ticket")
    if type(player) ~= "string" then error("a player's name expected", 2) end
    if (CM.player_count[player] or 0) > cm_config().player_tickets then
        S.warn("Unable to assign further chunkloading tickets to player " .. player .. " (on behalf of mod " .. mod .. ")")
        return nil
    end
    local tt = TYPES[ttype or "normal"]
    if not tt then error("a ticket is \"normal\" or \"entity\"", 2) end
    local t = new_ticket(mod, tt, dim, player)
    CM.player_count[player] = (CM.player_count[player] or 0) + 1
    table.insert(CM.tickets[dim], t)
    CM.used = true
    return t
end
function sc.chunks.release(t) if getmetatable(t) == Ticket then t:release() end end
function sc.chunks.available(dim)
    local mod = mod_of()
    dim = dim or cur_dim()
    return max_tickets(mod) - count_of(dim, mod)
end
function sc.chunks.available_for_player(player) return cm_config().player_tickets - (CM.player_count[player] or 0) end
function sc.chunks.max_tickets(mod) return max_tickets(mod or mod_of()) end
function sc.chunks.max_chunks(mod) return max_chunks(mod or mod_of()) end
-- getPersistentChunksFor: {{x, z, tickets = {...}}} in the order they were forced
function sc.chunks.forced(dim)
    dim = dim or cur_dim()
    local f, r = CM.forced[dim] or {}, {}
    for _, key in ipairs(f) do
        local e = f[key]
        local ts = {}
        for i, t in ipairs(e.tickets) do ts[i] = t end
        r[#r + 1] = {x = e.x, z = e.z, tickets = ts}
    end
    return r
end
function sc.chunks.tickets(dim)
    dim = dim or cur_dim()
    local mod, r = mod_of(), {}
    for _, t in ipairs(CM.tickets[dim] or {}) do if t.mod == mod then r[#r + 1] = t end end
    return r
end

-- ForgeChunkManager.loadWorld: the Lua mods' tickets from forcedchunks.dat, through their callbacks
local function cm_load(dim)
    CM.tickets[dim] = {}
    CM.forced[dim] = {}
    if not next(CM.callbacks) then return end
    local holders = S.forced_read(dim)
    if not holders then return end
    local lua_mods = {}
    for _, m in ipairs(S.mods()) do lua_mods[m] = true end
    local loaded, player_loaded = {}, {}
    for _, h in ipairs(holders) do
        local owner, is_player = h.owner, h.owner == "forge"
        if not is_player and not lua_mods[owner] then
            -- another front end's mod (the Forge layer reads its own), or a mod no longer here: Forge warns
            -- "Found chunkloading data for mod ... which is currently not available or active" for the latter
        elseif not is_player and not CM.callbacks[owner] then
            S.warn("The mod " .. owner .. " has registered persistent chunkloading data but doesn't seem to want to be called back with it - it will be removed from the world save")
        else
            for _, rec in ipairs(h.tickets or {}) do
                local mod = rec.mod or owner
                if lua_mods[mod] then
                    local t = new_ticket(mod, rec.type == 1 and 1 or 0, dim, rec.player)
                    t.data = rec.data or {}
                    local keep = true
                    if t.ttype == 1 then
                        local id = S.entity_by_uuid(dim, rec.uuid or "", rec.cx, rec.cz)
                        if id then t.entity, t.uuid, t.ecx, t.ecz = id, rec.uuid, rec.cx, rec.cz
                        else
                            S.warn("Failed to load persistent chunkloading entity " .. tostring(rec.uuid) .. " from store.")
                            keep = false
                        end
                    end
                    if keep then
                        if t.player then
                            player_loaded[mod] = player_loaded[mod] or {}
                            local per = player_loaded[mod]
                            per[t.player] = per[t.player] or {}
                            table.insert(per[t.player], t)
                        else
                            loaded[mod] = loaded[mod] or {}
                            table.insert(loaded[mod], t)
                        end
                    end
                end
            end
        end
    end
    for _, mod in ipairs(sorted_keys(loaded)) do
        local cb = CM.callbacks[mod]
        if cb then
            local list, max = loaded[mod], max_tickets(mod)
            if cb.ordered then
                local copylist = {}
                for i, t in ipairs(list) do copylist[i] = t end
                local ok, r = call(mod, dim, cb.ordered, copylist, dim, max)
                list = ok and type(r) == "table" and r or {}
            end
            if #list > max then
                S.warn(string.format("The mod %s has too many open chunkloading tickets: %d (max: %d). Excess will be dropped.", mod, #list, max))
                local cut = {}
                for i = 1, max do cut[i] = list[i] end
                list = cut
            end
            for _, t in ipairs(list) do table.insert(CM.tickets[dim], t) end
            local given = {}
            for i, t in ipairs(list) do given[i] = t end
            call(mod, dim, cb.loaded, given, dim)
        end
    end
    for _, mod in ipairs(sorted_keys(player_loaded)) do
        local cb = CM.callbacks[mod]
        if cb then
            local per = player_loaded[mod]
            if cb.player_ordered then
                local ok, r = call(mod, dim, cb.player_ordered, per, dim)
                per = ok and type(r) == "table" and r or {}
            end
            local all = {}
            for _, p in ipairs(sorted_keys(per)) do
                for _, t in ipairs(per[p]) do
                    all[#all + 1] = t
                    CM.player_count[p] = (CM.player_count[p] or 0) + 1
                    table.insert(CM.tickets[dim], t)
                end
            end
            call(mod, dim, cb.loaded, all, dim)
        end
    end
end

-- ForgeChunkManager.saveWorld: the Lua mods' tickets into forcedchunks.dat, beside the other front ends'
local function cm_save(dim)
    if not CM.used and not next(CM.callbacks) then return end
    local lua_mods = {}
    for _, m in ipairs(S.mods()) do lua_mods[m] = true end
    local by_owner, order = {}, {}
    for _, t in ipairs(CM.tickets[dim] or {}) do
        local owner = t.player and "forge" or t.mod
        if not by_owner[owner] then by_owner[owner] = {owner = owner, tickets = {}}; order[#order + 1] = owner end
        local rec = {type = t.ttype, depth = t.max_depth, data = t.data}
        if t.player then rec.player = t.player; rec.mod = t.mod end
        local write = true
        if t.ttype == 1 then
            local uuid, ecx, ecz = t.entity and S.entity_info(dim, t.entity)
            if uuid then rec.uuid, rec.cx, rec.cz = uuid, ecx, ecz else write = false end
        end
        if write then table.insert(by_owner[owner].tickets, rec) end
    end
    local holders = {}
    for _, o in ipairs(order) do holders[#holders + 1] = by_owner[o] end
    S.forced_write(dim, holders, lua_mods)
end

on("world", function(dim, op)
    if op == "load" then cm_load(dim)
    elseif op == "save" then cm_save(dim)
    else
        CM.forced[dim] = nil
        for _, t in ipairs(CM.tickets[dim] or {}) do
            if t.player then CM.player_count[t.player] = math.max(0, (CM.player_count[t.player] or 1) - 1) end
        end
        CM.tickets[dim] = nil
    end
end)

------------------------------------------------------------------------------------------------------------------------
-- fake players: FakePlayerFactory
------------------------------------------------------------------------------------------------------------------------
sc.fake_players = {}
local MINECRAFT_PROFILE = {name = "[Minecraft]", uuid = "41c82c877afb4024ba5713d2c99cae77"}
-- FakePlayerFactory.get(world, profile): one player per world and profile; profile = {name, uuid (32 hex digits)}
function sc.fake_players.get(dim, profile)
    dim = dim or cur_dim()
    if type(profile) == "string" then profile = {name = profile} end
    if type(profile) ~= "table" or type(profile.name) ~= "string" then error("sc.fake_players.get(dim, {name, uuid})", 2) end
    local uuid = profile.uuid and profile.uuid:gsub("-", ""):lower() or S.name_uuid(profile.name)
    return S.fake_player(dim, profile.name, uuid)
end
-- FakePlayerFactory.getMinecraft: the shared "[Minecraft]" player
function sc.fake_players.minecraft(dim) return sc.fake_players.get(dim, MINECRAFT_PROFILE) end

------------------------------------------------------------------------------------------------------------------------
-- data fixers: CompoundDataFixer.init / ModFixs.registerFix, and DataFixer.registerWalker
------------------------------------------------------------------------------------------------------------------------
local fixers, walkers = {}, {}
local FIX_TYPES = {}
for _, n in ipairs(S.datafix_types()) do FIX_TYPES[n] = true end
local ModFixs = {}
ModFixs.__index = ModFixs

sc.datafixers = {}
-- CompoundDataFixer.init(modid, version): the mod's data version, written into every chunk, player and level.dat
-- (ForgeDataVersion) from now on
function sc.datafixers.init(version)
    need_loading("sc.datafixers.init")
    local mod = mod_of()
    if type(version) ~= "number" then error("sc.datafixers.init(version)", 2) end
    if fixers[mod] then error("Attempted to initalize DataFixer for " .. mod .. " twice", 2) end
    S.datafix_init(mod, version)
    local f = setmetatable({mod = mod, ver = math.floor(version), fixes = {}}, ModFixs)
    fixers[mod] = f
    return f
end
-- ModFixs.registerFix(type, fix): fn(tag, version) changes the compound (an sc.nbt view) from data older than
-- fix_version - or returns a compound of its own (a view, or a table as sc.nbt.new takes), which the data becomes, as
-- fixTagCompound's return value is; types: level, player, chunk, block_entity, entity, item_instance, structure.
-- A fix past the mod's version is ignored with a warning, as Forge ignores it; the fixes of a type run by version,
-- one registered with a lower version than the last going before the first of a higher one (ModFixs.registerFix)
function ModFixs:register_fix(ftype, fix_version, fn)
    if not FIX_TYPES[ftype] or ftype == "options" then error("no fix type \"" .. tostring(ftype) .. "\"", 2) end
    if type(fix_version) ~= "number" or type(fn) ~= "function" then error("fixs:register_fix(type, version, function(tag))", 2) end
    if fix_version > self.ver then
        S.warn("[" .. self.mod .. "] Ignored fix registered for version: " .. fix_version .. " as the DataVersion of the game is: " .. self.ver)
        return
    end
    local l = self.fixes[ftype] or {}
    self.fixes[ftype] = l
    local fix = {version = fix_version, fn = fn}
    if #l > 0 and l[#l].version > fix_version then
        for x = 1, #l do
            if l[x].version > fix_version then table.insert(l, x, fix); return end
        end
    end
    l[#l + 1] = fix
end
function ModFixs:version() return self.ver end
function ModFixs:mod() return self.mod end
-- DataFixer.registerWalker(type, walker): fn(tag) visits every compound of the type and hands what it holds to
-- sc.datafixers.process(type, view), as IDataWalker.process calls IDataFixerData.process
function sc.datafixers.register_walker(ftype, fn)
    need_loading("sc.datafixers.register_walker")
    if not FIX_TYPES[ftype] or ftype == "options" then error("no fix type \"" .. tostring(ftype) .. "\"", 2) end
    walkers[ftype] = walkers[ftype] or {}
    table.insert(walkers[ftype], {fn = fn, mod = mod_of()})
    S.datafix_walker(ftype)
end
function sc.datafixers.process(ftype, view) return S.datafix_nested(ftype, view) end
function sc.datafixers.version(mod) local f = fixers[mod or mod_of()]; return f and f.ver or -1 end
-- IDataFixerData.getVersion: inside a fix or walker, the version the data being fixed was written with for the mod
-- ("minecraft": its DataVersion), -1 when it names none
function sc.datafixers.data_version(mod) return S.datafix_data_version(mod or mod_of()) end

-- a fix or walker that raises an error fails the load (false back to the engine), as the exception leaving
-- CompoundDataFixer.process does in Forge; the mod is not disabled for it (Forge's mod goes on), so the error is caught
-- here rather than at the mod's boundary
local function run_fix(mod, fn, view, ...)
    local ran, ok = call(mod, nil, function(...)
        local good, err = pcall(fn, view, ...)
        if not good then S.warn("a data fix of " .. mod .. " threw; the data is not loaded: " .. tostring(err)) return false end
        -- a compound of its own handed back: the data from now on (nbt = fix.fixTagCompound(nbt))
        if err ~= nil and err ~= view and (type(err) == "table" or type(err) == "userdata") then
            local copied, why = pcall(S.nbt_assign, view, err)
            if not copied then S.warn("a data fix of " .. mod .. " returned no compound: " .. tostring(why)) return false end
        end
        return true
    end, ...)
    return ran and ok
end
function G.datafix(mod, ftype, ver, view)
    local f = fixers[mod]
    if not f then return true end
    for _, fix in ipairs(f.fixes[ftype] or {}) do
        if fix.version > ver then
            if not run_fix(mod, fix.fn, view, ver) then return false end
        end
    end
    return true
end
-- IDataWalker.process(holder, tag, version): fn(view, version), version the data's DataVersion
function G.datawalk(ftype, view, version)
    for _, w in ipairs(walkers[ftype] or {}) do
        if not run_fix(w.mod, w.fn, view, version) then return false end
    end
    return true
end

-- sc.nbt.new([table]): a compound of the mod's own (an NBT view), for building data to hand to the engine
sc.nbt = {new = S.nbt_new}

------------------------------------------------------------------------------------------------------------------------
-- a mod's own registries: RegistryBuilder / IForgeRegistry
------------------------------------------------------------------------------------------------------------------------
local registries, reg_order = {}, {}
local Registry = {}
Registry.__index = Registry
local reg_channel

local function reg_assign(r, ids)
    -- ids: name -> id the registry's entries are to have now (the game's, a world's or the server's)
    r.by_id, r.ids = {}, {}
    for name, id in pairs(ids) do
        r.ids[name] = id
        if r.entries[name] then r.by_id[id] = r.entries[name] end
    end
    for _, name in ipairs(r.order) do
        local v = r.entries[name]
        if v then v.id = r.ids[name] end
    end
end
local function reg_fire(r, what, ...)
    local fn = r.callbacks[what]
    if fn then call(r.mod, nil, fn, ...) end
end
-- ForgeRegistry.clear + add for every entry, as GameData.injectSnapshot / revertToFrozen do it
local function reg_reload(r, ids)
    reg_fire(r, "on_clear", r.handle)
    reg_assign(r, ids)
    for _, name in ipairs(r.order) do
        local v = r.entries[name]
        if v and r.ids[name] then reg_fire(r, "on_add", v, r.ids[name]) end
    end
end

sc.registries = {}
-- RegistryBuilder: {name, min_id = 0, max_id, default = "mod:entry", persist = true (saveToDisc), sync = true,
-- allow_override, on_add = fn(value, id), on_clear = fn(registry), on_create = fn(registry)}
function sc.registries.create(def)
    need_loading("sc.registries.create")
    if type(def) ~= "table" then error("sc.registries.create{name, ...}", 2) end
    local name = full(def.name)
    if registries[name] then error("A registry of the name " .. name .. " already exists", 2) end
    local min, max = math.floor(def.min_id or 0), math.floor(def.max_id or 0x7FFFFFFE)
    if min < 0 or max < min then error("the registry's ids are min_id <= max_id, from 0", 2) end
    local r = {name = name, mod = mod_of(), min = min, max = max, default = def.default and full(def.default),
               persist = def.persist ~= false, sync = def.sync ~= false, allow_override = def.allow_override and true or false,
               entries = {}, owners = {}, order = {}, game = {}, ids = {}, by_id = {}, missing = {},
               callbacks = {on_add = def.on_add, on_clear = def.on_clear, on_create = def.on_create}}
    r.handle = setmetatable({}, {__index = function(_, k) return Registry[k] end, __reg = r})
    registries[name] = r
    reg_order[#reg_order + 1] = name
    if r.sync and not reg_channel then
        reg_channel = sc.net.channel("SC|reg")
        reg_channel:on(function(msg) G.registries_sync(msg) end)
    end
    reg_fire(r, "on_create", r.handle)
    return r.handle
end
local function reg_of(h)
    local mt = getmetatable(h)
    local r = mt and mt.__reg
    if not r then error("a registry expected", 3) end
    return r
end
-- IForgeRegistry.register: the lowest free id from min_id; a name registered twice is an error unless the registry
-- allows overrides (then another mod's entry replaces it under the same id)
function Registry:register(name, value)
    local r = reg_of(self)
    need_loading("registry:register")
    name = full(name)
    value = value == nil and {} or value
    if type(value) ~= "table" then error("an entry is a table", 2) end
    local id
    if r.entries[name] then
        if not r.allow_override or r.owners[name] == mod_of() then
            error("The name " .. name .. " has been registered twice, for " .. tostring(r.entries[name]) .. " and " .. tostring(value) .. ".", 2)
        end
        id = r.game[name]
    else
        id = r.min
        local used = {}
        for _, v in pairs(r.game) do used[v] = true end
        while used[id] do id = id + 1 end
        if id > r.max then error(string.format("Invalid id %d - maximum id range exceeded.", id), 2) end
        r.order[#r.order + 1] = name
    end
    local old = r.entries[name]
    value.registry_name = name
    value.id = id
    r.entries[name] = value
    r.owners[name] = mod_of()
    r.game[name] = id
    r.ids[name] = id
    r.by_id[id] = value
    reg_fire(r, "on_add", value, id, old)
    return value
end
function Registry:name() return reg_of(self).name end
function Registry:get(name)
    local r = reg_of(self)
    local v = r.entries[full(name)]
    if v == nil and r.default then v = r.entries[r.default] end
    return v
end
function Registry:get_id(name)
    local r = reg_of(self)
    local id = r.ids[full(name)]
    if id == nil and r.default then id = r.ids[r.default] end
    return id or -1
end
function Registry:get_by_id(id)
    local r = reg_of(self)
    local v = r.by_id[id]
    if v == nil and r.default then v = r.entries[r.default] end
    return v
end
function Registry:name_of(id)
    local v = reg_of(self).by_id[id]
    return v and v.registry_name
end
function Registry:contains(name) return reg_of(self).entries[full(name)] ~= nil end
function Registry:keys()
    local r, out = reg_of(self), {}
    for _, n in ipairs(r.order) do out[#out + 1] = n end
    return out
end
function Registry:values()
    local r, out = reg_of(self), {}
    for _, n in ipairs(r.order) do out[#out + 1] = r.entries[n] end
    return out
end
function Registry:entries()
    local r, out = reg_of(self), {}
    for _, n in ipairs(r.order) do out[#out + 1] = {name = n, id = r.ids[n], value = r.entries[n]} end
    return out
end
function Registry:size() return #reg_of(self).order end
function Registry:default_key() return reg_of(self).default end
function sc.registries.get(name)
    local r = registries[full(name)]
    return r and r.handle
end
function sc.registries.list()
    local out = {}
    for i, n in ipairs(reg_order) do out[i] = n end
    return out
end

-- the numbers a world (or the server) gives a registry, FML's way: the world's own for the entries it knows, the
-- game's for the others where free, else the lowest free; a name the world has that is not registered keeps its
-- number reserved
local function reg_merge(r, world)
    local ids, used, missing = {}, {}, {}
    for name, id in pairs(world) do
        if type(id) == "number" and id >= 0 then
            used[id] = true
            if r.entries[name] then ids[name] = id else missing[name] = id end
        end
    end
    for _, name in ipairs(r.order) do
        if ids[name] == nil then
            local id = r.game[name]
            if used[id] then
                id = r.min
                while used[id] do id = id + 1 end
            end
            ids[name] = id
            used[id] = true
        end
    end
    return ids, missing
end

-- level.dat's FML/Registries as a world opens (an empty map for a world that has none)
function G.registries_world(map)
    for _, name in ipairs(reg_order) do
        local r = registries[name]
        if r.persist then
            local world = map[name]
            if world then
                local ids, missing = reg_merge(r, world)
                r.missing = missing
                reg_reload(r, ids)
            else
                r.missing = {}
                reg_reload(r, r.game)
            end
        end
    end
end
-- FMLContainer.getDataForWriting: each persistent registry's numbers, the reserved ones too
function G.registries_save()
    local out
    for _, name in ipairs(reg_order) do
        local r = registries[name]
        if r.persist then
            local ids = {}
            for n, id in pairs(r.ids) do if r.entries[n] then ids[n] = id end end
            for n, id in pairs(r.missing) do ids[n] = id end
            out = out or {}
            out[name] = ids
        end
    end
    return out
end
-- FML's handshake RegistryData: the server's numbers to a joining client, which takes them until it disconnects
local function reg_payload()
    local lines = {}
    for _, name in ipairs(reg_order) do
        local r = registries[name]
        if r.sync then
            for _, n in ipairs(r.order) do lines[#lines + 1] = name .. "\t" .. n .. "\t" .. tostring(r.ids[n]) end
        end
    end
    return table.concat(lines, "\n")
end
function G.registries_sync(msg)
    if not msg.remote then return end
    local maps = {}
    for line in (msg.data .. "\n"):gmatch("([^\n]*)\n") do
        local reg, n, id = line:match("^([^\t]+)\t([^\t]+)\t(%-?%d+)$")
        if reg then maps[reg] = maps[reg] or {}; maps[reg][n] = tonumber(id) end
    end
    for reg, ids in pairs(maps) do
        local r = registries[reg]
        if r and r.sync then reg_reload(r, reg_merge(r, ids)) end
    end
end
on("bus", function(name, arg)
    if name == "player_join" and reg_channel and arg then
        local data = reg_payload()
        if data ~= "" then pcall(reg_channel.send_to, reg_channel, arg, data) end
    elseif name == "client_disconnect" then
        -- GameData.revertToFrozen
        for _, n in ipairs(reg_order) do
            local r = registries[n]
            if r.sync then r.missing = {}; reg_reload(r, r.game) end
        end
    end
end)
on("lifecycle", function(phase)
    if phase == "init" and #reg_order > 0 then S.regids_hook() end
end)

------------------------------------------------------------------------------------------------------------------------
-- loot: LootTableList, LootFunctionManager, LootConditionManager, LootTableLoadEvent's pools and entries
------------------------------------------------------------------------------------------------------------------------
local loot_tables, loot_order, loot_functions, loot_conditions = {}, {}, {}, {}
-- LootTableList's own, as its static fields register them
for _, n in ipairs({"empty", "chests/spawn_bonus_chest", "chests/end_city_treasure", "chests/simple_dungeon",
        "chests/village_blacksmith", "chests/abandoned_mineshaft", "chests/nether_bridge", "chests/stronghold_library",
        "chests/stronghold_crossing", "chests/stronghold_corridor", "chests/desert_pyramid", "chests/jungle_temple",
        "chests/jungle_temple_dispenser", "chests/igloo_chest", "chests/woodland_mansion", "entities/witch", "entities/blaze",
        "entities/creeper", "entities/spider", "entities/cave_spider", "entities/giant", "entities/silverfish",
        "entities/enderman", "entities/guardian", "entities/elder_guardian", "entities/shulker", "entities/iron_golem",
        "entities/snowman", "entities/rabbit", "entities/chicken", "entities/pig", "entities/polar_bear", "entities/horse",
        "entities/donkey", "entities/mule", "entities/zombie_horse", "entities/skeleton_horse", "entities/cow",
        "entities/mushroom_cow", "entities/wolf", "entities/ocelot", "entities/sheep", "entities/sheep/white",
        "entities/sheep/orange", "entities/sheep/magenta", "entities/sheep/light_blue", "entities/sheep/yellow",
        "entities/sheep/lime", "entities/sheep/pink", "entities/sheep/gray", "entities/sheep/silver", "entities/sheep/cyan",
        "entities/sheep/purple", "entities/sheep/blue", "entities/sheep/brown", "entities/sheep/green", "entities/sheep/red",
        "entities/sheep/black", "entities/bat", "entities/slime", "entities/magma_cube", "entities/ghast", "entities/squid",
        "entities/endermite", "entities/zombie", "entities/zombie_pigman", "entities/skeleton", "entities/wither_skeleton",
        "entities/stray", "entities/husk", "entities/zombie_villager", "entities/villager", "entities/evocation_illager",
        "entities/vindication_illager", "entities/llama", "entities/parrot", "entities/vex", "entities/ender_dragon",
        "gameplay/fishing", "gameplay/fishing/junk", "gameplay/fishing/treasure", "gameplay/fishing/fish"}) do
    loot_tables["minecraft:" .. n] = true
    loot_order[#loot_order + 1] = "minecraft:" .. n
end
local VANILLA_LOOT_TABLES = #loot_order
sc.loot = {}
-- LootTableList.register: the mod's table (assets/<mod>/loot_tables/<path>.json), by its full name (a
-- ResourceLocation's, lower case); a name already in the set - vanilla's own included - is refused
function sc.loot.register(name)
    name = full(name):lower()
    if loot_tables[name] then error(name .. " is already a registered built-in loot table", 2) end
    loot_tables[name] = true
    loot_order[#loot_order + 1] = name
    return name
end
-- LootTableList.getAll: vanilla's and the mods' tables, in the order its HashSet<ResourceLocation> iterates them
-- (ResourceLocation.hashCode, 31 * namespace + path; the names added in registration order)
function sc.loot.all()
    return S.resource_set_order(loot_order)
end
-- the mods' own tables alone, in registration order
function sc.loot.registered()
    local out = {}
    for i = VANILLA_LOOT_TABLES + 1, #loot_order do out[#out + 1] = loot_order[i] end
    return out
end
-- the serializers LootFunctionManager and LootConditionManager register themselves (loot.c VANILLA_*): taken names
local VANILLA_LOOT_FUNCTIONS, VANILLA_LOOT_CONDITIONS = {}, {}
for _, n in ipairs({"set_count", "enchant_with_levels", "enchant_randomly", "set_nbt", "furnace_smelt", "looting_enchant",
                    "set_damage", "set_attributes", "set_data"}) do VANILLA_LOOT_FUNCTIONS["minecraft:" .. n] = true end
for _, n in ipairs({"random_chance", "random_chance_with_looting", "entity_properties", "killed_by_player",
                    "entity_scores"}) do VANILLA_LOOT_CONDITIONS["minecraft:" .. n] = true end
-- LootFunctionManager.registerFunction: {apply = fn(stack, random, ctx, json) -> stack, validate = fn(json) -> bool}
-- or the function alone; a table's "function": "mod:name" reaches it
function sc.loot.register_function(name, def)
    name = full(name):lower()
    if type(def) == "function" then def = {apply = def} end
    if type(def) ~= "table" or type(def.apply) ~= "function" then error("sc.loot.register_function(name, {apply = fn})", 2) end
    if loot_functions[name] or VANILLA_LOOT_FUNCTIONS[name] then error("Can't register item function " .. name .. ", name is already taken", 2) end
    loot_functions[name] = {apply = def.apply, validate = def.validate, mod = mod_of()}
    S.loot_hook()
end
-- LootConditionManager.registerCondition: {test = fn(random, ctx, json) -> bool, validate = fn(json) -> bool}
function sc.loot.register_condition(name, def)
    name = full(name):lower()
    if type(def) == "function" then def = {test = def} end
    if type(def) ~= "table" or type(def.test) ~= "function" then error("sc.loot.register_condition(name, {test = fn})", 2) end
    if loot_conditions[name] or VANILLA_LOOT_CONDITIONS[name] then error("Can't register item condition class " .. name .. ", name is already taken", 2) end
    loot_conditions[name] = {test = def.test, validate = def.validate, mod = mod_of()}
    S.loot_hook()
end
-- LootTable.generateLootForPools: {looted = id, killer = id, luck, dimension} -> stacks
function sc.loot.generate(name, ctx, seed) return S.loot_generate(name, ctx, seed) end
function sc.loot.exists(name) return S.loot_loads(name) end

function G.loot_function(name, json, stack, random, ctx)
    local f = loot_functions[name]
    if not f then return stack == nil and false or nil end
    if stack == nil then   -- validating the table
        if not f.validate then return true end
        local ok, r = call(f.mod, nil, f.validate, json)
        return ok and r ~= false
    end
    local ok, r = call(f.mod, ctx and ctx.dimension, f.apply, stack, random, ctx, json)
    if ok and r ~= nil then return r end
    return stack
end
function G.loot_condition(name, json, random, ctx)
    local c = loot_conditions[name]
    if not c then return false end
    if random == nil then
        if not c.validate then return true end
        local ok, r = call(c.mod, nil, c.validate, json)
        return ok and r ~= false
    end
    local ok, r = call(c.mod, ctx and ctx.dimension, c.test, random, ctx, json)
    return ok and r and true or false
end

-- LootTableLoadEvent's LootTable: pools by name (Forge's names: a pool's "name", or "main", "pool1", ... in a
-- vanilla table), entries by name ("entryName", or the item's or table's name, "empty"; "#n" on a repeat)
local LootTable, LootPool = {}, {}
LootTable.__index, LootPool.__index = LootTable, LootPool
-- ForgeHooks.readPoolName / readLootEntryName (LootTableContext) as the table deserializes: a pool's own name, else -
-- in minecraft's namespace - "main" for the first unnamed pool and "pool<n>" for the n+1th; an entry's entryName, else
-- the item's or table's name or "empty", with "#<x>" (the first free) on a name the pool already has. Outside
-- minecraft's namespace an unnamed pool or a repeated name throws, as Forge's JsonParseException fails such a table
-- (loot.c forge_loot_names_ok keeps it from loading at all). Returns nil or that message.
local function pool_names(t, table_name)
    local vanilla = not table_name or (table_name:match("^([^:]*):") or "minecraft") == "minecraft"
    local unnamed = 0
    for pi, p in ipairs(t.pools) do
        if p.name == nil then
            unnamed = unnamed + 1
            if not vanilla then return 'Loot Table "' .. table_name .. '" Missing `name` entry for pool #' .. (unnamed - 1) end
            p.name = unnamed == 1 and "main" or ("pool" .. (unnamed - 1))
        elseif type(p.name) ~= "string" then
            p.name = tostring(p.name)   -- JsonUtils.getString: a primitive's text
        end
        local seen = {}
        for ei, e in ipairs(p.entries or {}) do
            local n = e.entryName
            if n == nil then
                if e.type == "item" or e.type == "loot_table" then n = e.name elseif e.type == "empty" then n = "empty" end
            end
            if n ~= nil then n = tostring(n) end
            if n == nil or seen[n] then
                if not vanilla then
                    return 'Loot Table "' .. table_name .. '" Duplicate entry name "' .. tostring(n) .. '" for pool #' ..
                        (unnamed - 1) .. ' entry #' .. (ei - 1)
                end
                local base, x = tostring(n), 0
                while seen[base .. "#" .. x] do x = x + 1 end
                n = base .. "#" .. x
            end
            e.entryName = n
            seen[n] = true
        end
    end
end
function sc.loot.table(json, name)
    local t = type(json) == "string" and sc.json.decode(json) or json
    if type(t) ~= "table" then error("sc.loot.table: a loot table's JSON expected", 2) end
    t.pools = t.pools or {}
    local bad = pool_names(t, name and full(name))
    if bad then error(bad, 2) end
    return setmetatable({data = t, table_name = name}, LootTable)
end
function LootTable:pool(name)
    for _, p in ipairs(self.data.pools) do if p.name == name then return setmetatable({data = p}, LootPool) end end
end
function LootTable:pools()
    local r = {}
    for i, p in ipairs(self.data.pools) do r[i] = p.name end
    return r
end
function LootTable:add_pool(p)
    if type(p) ~= "table" or type(p.name) ~= "string" then error("a pool needs a name", 2) end
    for _, o in ipairs(self.data.pools) do if o.name == p.name then error("Attempted to add a duplicate pool to loot table: " .. p.name, 2) end end
    p.rolls = p.rolls or 1
    p.entries = p.entries or {}
    table.insert(self.data.pools, p)
    pool_names(self.data)   -- its entries' names, as a LootPool's are given them when it is made
    return setmetatable({data = p}, LootPool)
end
function LootTable:remove_pool(name)
    for i, p in ipairs(self.data.pools) do if p.name == name then table.remove(self.data.pools, i); return p end end
end
function LootTable:json() return sc.json.encode(self.data) end
function LootPool:name() return self.data.name end
function LootPool:entry(name)
    for _, e in ipairs(self.data.entries or {}) do if e.entryName == name then return e end end
end
function LootPool:add_entry(e)
    if type(e) ~= "table" then error("an entry is a table", 2) end
    self.data.entries = self.data.entries or {}
    local n = e.entryName or e.name or "empty"
    for _, o in ipairs(self.data.entries) do if o.entryName == n then error("Attempted to add a duplicate entry to pool: " .. n, 2) end end
    e.entryName = n
    e.type = e.type or "item"
    e.weight = e.weight or 1
    table.insert(self.data.entries, e)
    return e
end
function LootPool:remove_entry(name)
    for i, e in ipairs(self.data.entries or {}) do if e.entryName == name then table.remove(self.data.entries, i); return e end end
end
function LootPool:set_rolls(min, max) self.data.rolls = max and {min = min, max = max} or min end
function LootPool:set_bonus_rolls(min, max) self.data.bonus_rolls = max and {min = min, max = max} or min end
function LootPool:rolls() return self.data.rolls end
function LootPool:add_condition(c) self.data.conditions = self.data.conditions or {}; table.insert(self.data.conditions, c) end

------------------------------------------------------------------------------------------------------------------------
-- what the other parts (mod_lua_fluid.lua, mod_lua_gui.lua, mod_lua_struct.lua, each run with G after this) share
------------------------------------------------------------------------------------------------------------------------
G._S, G._sc, G._on, G._call, G._full, G._need_loading, G._copy, G._sorted_keys, G._cur_dim =
    S, sc, on, call, full, need_loading, copy, sorted_keys, cur_dim

function G.close()
    block_colors, item_colors = {}, {}
end

return G
