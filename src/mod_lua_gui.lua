-- mod_lua_gui.lua - screens past vanilla's shapes: Forge's IGuiHandler, Container and GuiContainer (sc.gui.container),
-- and a GuiScreen of the mod's own (sc.gui.screen). The C half is mod_lua_gui.c, which opens the server's windows and
-- shows the client's screens; this is their bookkeeping and the calls into the mods' functions.
local G = ...
local S, sc, on, call, full, need_loading = G._S, G._sc, G._on, G._call, G._full, G._need_loading

local containers, screens, by_mod = {}, {}, {}   -- "mod:name" -> definition; mod -> its containers by gui id
local wins, cli = {}, {}                          -- server window handle -> {def, ctx}; client screen handle -> {def, gui}

local WIDGETS = "minecraft:textures/gui/widgets.png"

local function hook() S.gui_hook() end
on("lifecycle", function(phase) if phase == "ready" and (next(containers) or next(screens)) then hook() end end)
on("world", function() if next(containers) or next(screens) then hook() end end)

-- the slots of a definition: its own, then the player's inventory (Container.addSlotToContainer's order, as vanilla's
-- containers add the 27 and then the hotbar) - each {code, x, y}: code >= 0 the own slot's ordinal, < 0 the player's
-- inventory slot -1 - code
local function layout(def)
    local l = {}
    for i, s in ipairs(def.slots) do l[#l + 1] = {i - 1, s.x, s.y} end
    local p = def.player_inventory
    if p then
        for row = 0, 2 do
            for col = 0, 8 do l[#l + 1] = {-1 - (9 + row * 9 + col), p.x + col * 18, p.y + row * 18} end
        end
        for col = 0, 8 do l[#l + 1] = {-1 - col, p.x + col * 18, p.y + 58} end
    end
    return l
end

local function widgets_of(t)
    local buttons, fields = {}, {}
    for i, b in ipairs(t.buttons or {}) do
        buttons[i] = {id = b.id or (i - 1), x = b.x or 0, y = b.y or 0, w = b.w or b.width or 200, h = b.h or b.height or 20,
                      text = b.text or "", enabled = b.enabled ~= false, visible = b.visible ~= false}
    end
    for i, f in ipairs(t.fields or {}) do
        fields[i] = {id = f.id or (i - 1), x = f.x or 0, y = f.y or 0, w = f.w or f.width or 100, h = f.h or f.height or 20,
                     text = f.text or "", max = f.max or 32, focused = false}
    end
    return buttons, fields
end

-- sc.gui.container{name, title, width, height, background, slots = {{x, y [, slot, output, valid, limit, can_take,
-- on_take]}}, player_inventory = {x, y} | false, storage = "tile" | "functions", get, set, data, on_data, transfer,
-- buttons, on_button, on_button_client, fields, on_text, draw, draw_fg, draw_post, tooltip, usable, on_open, on_close}: Forge's
-- IGuiHandler's server and client elements in one, opened with sc.gui.open(name, player [, x, y, z])
function sc.gui.container(def)
    need_loading("sc.gui.container")
    if type(def) ~= "table" or type(def.name) ~= "string" then error("sc.gui.container{name, ...}", 2) end
    local name = full(def.name)
    if containers[name] or screens[name] then error("a screen called " .. name .. " is already registered", 2) end
    local d = {}
    for k, v in pairs(def) do d[k] = v end
    d.name, d.mod = name, S.cur_mod()
    d.width, d.height = def.width or 176, def.height or 166
    d.slots = {}
    for i, s in ipairs(def.slots or {}) do
        if type(s) ~= "table" or type(s.x) ~= "number" or type(s.y) ~= "number" then error("slot " .. i .. " needs x and y", 2) end
        d.slots[i] = s
    end
    if def.player_inventory == nil then d.player_inventory = {x = 8, y = d.height - 82}
    elseif def.player_inventory == false then d.player_inventory = nil
    else
        d.player_inventory = {x = def.player_inventory.x or def.player_inventory[1] or 8,
                              y = def.player_inventory.y or def.player_inventory[2] or 84}
    end
    if #d.slots == 0 and not d.player_inventory then error("a container with no slots", 2) end
    d.storage = def.storage or "tile"
    if d.storage == "functions" and (type(def.get) ~= "function" or type(def.set) ~= "function") then
        error("storage = \"functions\" needs get(ctx, slot) and set(ctx, slot, stack)", 2)
    end
    by_mod[d.mod] = by_mod[d.mod] or {}
    table.insert(by_mod[d.mod], d)
    d.id = #by_mod[d.mod] - 1   -- the mod's gui id, which FML's OpenGui carries
    containers[name] = d
    hook()
    return name
end

-- sc.gui.screen{name, draw, buttons, fields, on_button, on_text, on_mouse, on_drag, on_key, on_wheel, on_open,
-- on_close, on_tick, pauses, background}: a GuiScreen, shown on the client with sc.gui.show(name [, data])
function sc.gui.screen(def)
    need_loading("sc.gui.screen")
    if type(def) ~= "table" or type(def.name) ~= "string" then error("sc.gui.screen{name, ...}", 2) end
    local name = full(def.name)
    if containers[name] or screens[name] then error("a screen called " .. name .. " is already registered", 2) end
    local d = {}
    for k, v in pairs(def) do d[k] = v end
    d.name, d.mod = name, S.cur_mod()
    screens[name] = d
    hook()
    return name
end

local function player_dim(player)
    local ok, p = pcall(sc.players.get, player)
    return ok and p and p.dimension or 0
end

-- FMLNetworkHandler.openGui on the server: the container for that player, over the tile at x, y, z (or nowhere)
local function open_container(def, player, x, y, z)
    local handle = S.gui_handle()
    local has_pos = type(x) == "number" and type(y) == "number" and type(z) == "number"
    local dim = player_dim(player)
    local ctx = {player = player, dimension = dim, handle = handle, name = def.name, data = {}}
    if has_pos then ctx.x, ctx.y, ctx.z = math.floor(x), math.floor(y), math.floor(z) end
    local codes, inv = {}, {}
    for i, t in ipairs(layout(def)) do codes[i] = t[1] end
    for i, s in ipairs(def.slots) do inv[i] = def.storage == "tile" and (s.slot or (i - 1)) or -1 end
    wins[handle] = {def = def, ctx = ctx}
    local window = S.gui_open_window(handle, player, def.mod, def.id, dim, ctx.x, ctx.y, ctx.z, codes, inv)
    if window == 0 then wins[handle] = nil; return nil end
    ctx.window = window
    if def.on_open then call(def.mod, dim, def.on_open, ctx) end
    return window
end

do
    local orig_open = sc.gui.open
    sc.gui.open = function(name, player, x, y, z, ...)
        local def = type(name) == "string" and containers[full(name)]
        if def then
            if type(player) ~= "string" then
                error("sc.gui.open(" .. def.name .. ", player [, x, y, z]): a container opens for a player, on the server", 2)
            end
            return open_container(def, player, x, y, z)
        end
        if type(name) == "string" and screens[full(name)] then return sc.gui.show(name, player) end
        return orig_open(name, player, x, y, z, ...)
    end
end
-- EntityPlayer.closeScreen (a player on the server), or the client's screen
function sc.gui.close(player)
    if player then S.gui_close_window(player) else S.gui_hide() end
end
-- the open containers of a player (on the server): each the ctx its functions get
function sc.gui.windows(player)
    local r = {}
    for _, w in pairs(wins) do if not player or w.ctx.player == player then r[#r + 1] = w.ctx end end
    return r
end

local function entry(handle) return wins[handle] or cli[handle] end
local function ctx_of(e) return e.ctx or e.gui end
local function dim_of(e) local c = ctx_of(e); return c and c.dimension end

------------------------------------------------------------------------ the server's side
function G.gui_data(handle)
    local e = wins[handle]
    if not e or not e.def.data then return nil end
    local ok, r = call(e.def.mod, e.ctx.dimension, e.def.data, e.ctx)
    return ok and type(r) == "table" and r or nil
end
function G.gui_get(handle, ord)
    local e = wins[handle]
    if not e then return nil end
    local ok, r = call(e.def.mod, e.ctx.dimension, e.def.get, e.ctx, ord + 1)
    return ok and r or nil
end
function G.gui_set(handle, ord, stack)
    local e = wins[handle]
    if e then call(e.def.mod, e.ctx.dimension, e.def.set, e.ctx, ord + 1, stack) end
end
function G.gui_valid(handle, ord, stack)
    local e = entry(handle)
    local s = e and e.def.slots and e.def.slots[ord + 1]
    if not s then return nil end
    if s.output then return false end
    if s.valid and stack then
        local ok, r = call(e.def.mod, dim_of(e), s.valid, ctx_of(e), stack)
        return ok and r ~= false
    end
    return nil
end
function G.gui_limit(handle, ord)
    local e = entry(handle)
    local s = e and e.def.slots and e.def.slots[ord + 1]
    return s and s.limit or nil
end
function G.gui_can_take(handle, ord)
    local e = entry(handle)
    local s = e and e.def.slots and e.def.slots[ord + 1]
    if not s or not s.can_take then return nil end
    local ok, r = call(e.def.mod, dim_of(e), s.can_take, ctx_of(e))
    return ok and r ~= false
end
function G.gui_taken(handle, ord, stack)
    local e = wins[handle]
    local s = e and e.def.slots[ord + 1]
    if s and s.on_take then call(e.def.mod, e.ctx.dimension, s.on_take, e.ctx, stack) end
end
function G.gui_usable(handle)
    local e = wins[handle]
    if not e or not e.def.usable then return nil end
    local ok, r = call(e.def.mod, e.ctx.dimension, e.def.usable, e.ctx)
    return ok and r ~= false
end
-- transferStackInSlot: def.transfer(ctx, slot, own) gives the ranges {first, last [, reverse]} (1-based and inclusive,
-- over the container's slots: its own, then the player's 27 and the hotbar) to merge into in order; nil is the
-- default rule (own to the player's, the player's to the own)
function G.gui_transfer(handle, index, count)
    local e = entry(handle)
    if not e or not e.def.transfer then return nil end
    local ok, r = call(e.def.mod, dim_of(e), e.def.transfer, ctx_of(e), index + 1, #e.def.slots)
    if not ok or type(r) ~= "table" then return nil end
    local ranges = {}
    for _, t in ipairs(r) do
        if type(t) == "table" and type(t[1]) == "number" then
            ranges[#ranges + 1] = {t[1] - 1, (t[2] or t[1]), t.reverse or t[3] or false}
        end
    end
    return ranges
end
function G.gui_button(handle, id)
    local e = wins[handle]
    if not e or not e.def.on_button then return false end
    local ok, r = call(e.def.mod, e.ctx.dimension, e.def.on_button, e.ctx, id)
    return ok and r ~= false
end
function G.gui_closed(handle, client)
    local e = client and cli[handle] or (not client and wins[handle])
    if not e then return end
    if e.def.on_close then call(e.def.mod, dim_of(e), e.def.on_close, ctx_of(e)) end
    if client then cli[handle] = nil else wins[handle] = nil end
end

------------------------------------------------------------------------ the client's side
local function new_gui(def, window, x, y, z, data)
    local buttons, fields = widgets_of(def)
    local gui = {name = def.name, window = window, x = x, y = y, z = z, width = def.width, height = def.height,
                 left = 0, top = 0, data = data or {}, buttons = buttons, fields = fields, mouse_x = 0, mouse_y = 0}
    function gui.close() S.gui_hide() end
    function gui.field(_, id) for _, f in ipairs(fields) do if f.id == id then return f end end end
    function gui.button(_, id) for _, b in ipairs(buttons) do if b.id == id then return b end end end
    function gui.text_width(_, s) return S.gui_text_width(s) end
    return gui
end

function G.gui_client_open(window, mod, gui_id, x, y, z)
    local def = by_mod[mod] and by_mod[mod][gui_id + 1]
    if not def then return nil end
    local handle = S.gui_handle()
    local gui = new_gui(def, window, x, y, z)
    cli[handle] = {def = def, gui = gui, container = true}
    local triples = {}
    for _, t in ipairs(layout(def)) do triples[#triples + 1] = t[1]; triples[#triples + 1] = t[2]; triples[#triples + 1] = t[3] end
    if def.on_open_client then call(def.mod, nil, def.on_open_client, gui) end
    return handle, def.width, def.height, triples
end

-- sc.gui.show(name [, data]): Minecraft.displayGuiScreen with the mod's screen, on the client
function sc.gui.show(name, data)
    local def = screens[full(name)]
    if not def then error("no screen " .. tostring(name), 2) end
    local _, remote = S.cur_world()
    if remote == false then error("sc.gui.show is the client's (World.isRemote is false here)", 2) end
    local handle = S.gui_handle()
    local gui = new_gui(def, 0, nil, nil, nil, data)
    cli[handle] = {def = def, gui = gui, container = false}
    if def.on_open then call(def.mod, nil, def.on_open, gui) end
    if not S.gui_show(handle) then cli[handle] = nil; return false end
    return true
end

function G.gui_resize(handle, w, h)
    local e = cli[handle]
    if not e then return end
    e.gui.screen_width, e.gui.screen_height = w, h
    if e.container then e.gui.left, e.gui.top = math.floor((w - e.def.width) / 2), math.floor((h - e.def.height) / 2) end
    if e.def.on_resize then call(e.def.mod, nil, e.def.on_resize, e.gui, w, h) end
end
-- Container.updateProgressBar: gui.data[n] of the n-th value data() gave on the server
function G.gui_property(handle, prop, value)
    local e = cli[handle]
    if not e then return end
    e.gui.data[prop + 1] = value
    if e.def.on_data then call(e.def.mod, nil, e.def.on_data, e.gui, prop + 1, value) end
end
function G.gui_client_tick(handle)
    local e = cli[handle]
    if not e then return end
    e.gui.ticks = (e.gui.ticks or 0) + 1
    if e.def.on_tick then call(e.def.mod, nil, e.def.on_tick, e.gui) end
end
function G.gui_pauses(handle)
    local e = cli[handle]
    return e and e.def.pauses ~= false
end

-- GuiButton.drawButton: the widgets texture's two halves, the label centred (14737632, 16777120 hovered, 10526880 off)
local function draw_button(draw, b, ox, oy, mx, my)
    if not b.visible then return end
    local x, y = ox + b.x, oy + b.y
    local hovered = mx >= x and my >= y and mx < x + b.w and my < y + b.h
    local v = not b.enabled and 46 or hovered and 86 or 66
    local half = math.floor(b.w / 2)
    draw:color(1, 1, 1, 1)
    draw:bind(WIDGETS)
    draw:enable("blend")
    local function quad(qx, qw, u)
        local u0, u1, v0, v1 = u / 256, (u + qw) / 256, v / 256, (v + b.h) / 256
        draw:draw("quads", "tex", {qx, y + b.h, 0, u0, v1, qx + qw, y + b.h, 0, u1, v1, qx + qw, y, 0, u1, v0, qx, y, 0, u0, v0})
    end
    quad(x, half, 0)
    quad(x + half, b.w - half, 200 - (b.w - half))
    local c = not b.enabled and 0xFFA0A0A0 or hovered and 0xFFFFFFA0 or 0xFFE0E0E0
    draw:text(b.text, x + math.floor((b.w - S.gui_text_width(b.text)) / 2), y + math.floor((b.h - 8) / 2), c, true)
end

-- GuiTextField.drawTextBox: its border, its text, the cursor blinking every 6 ticks
local function draw_field(draw, f, ox, oy, ticks)
    local x, y = ox + f.x, oy + f.y
    draw:rect(x - 1, y - 1, f.w + 2, f.h + 2, 0xFFA0A0A0)
    draw:rect(x, y, f.w, f.h, 0xFF000000)
    local text = f.text
    if f.focused and math.floor((ticks or 0) / 6) % 2 == 0 then text = text .. "_" end
    draw:text(text, x + 4, y + math.floor((f.h - 8) / 2), 0xFFE0E0E0, true)
end

function G.gui_draw(handle, layer, mx, my, draw)
    local e = cli[handle]
    if not e then return end
    local def, gui = e.def, e.gui
    gui.mouse_x, gui.mouse_y = mx, my
    if not gui.screen_width then G.gui_resize(handle, draw.width, draw.height) end
    if e.container then
        if layer == 0 then
            -- drawGuiContainerBackgroundLayer: the background texture, the mod's drawing (progress bars), the buttons
            if def.background then
                local u1, v1 = def.width / 256, def.height / 256
                local l, t = gui.left, gui.top
                draw:color(1, 1, 1, 1)
                draw:bind(def.background)
                draw:draw("quads", "tex", {l, t + def.height, 0, 0, v1, l + def.width, t + def.height, 0, u1, v1,
                                           l + def.width, t, 0, u1, 0, l, t, 0, 0, 0})
            end
            if def.draw then call(def.mod, nil, def.draw, gui, draw) end
            for _, b in ipairs(gui.buttons) do draw_button(draw, b, gui.left, gui.top, mx, my) end
        elseif layer == 1 then
            -- drawGuiContainerForegroundLayer, at guiLeft / guiTop: the title and "Inventory", as GuiChest draws them
            if def.title ~= false then
                draw:text(def.title or def.name, 8, 6, 0xFF404040, false)
                if def.player_inventory then
                    draw:text("Inventory", def.player_inventory.x, def.player_inventory.y - 11, 0xFF404040, false)
                end
            end
            if def.draw_fg then call(def.mod, nil, def.draw_fg, gui, draw) end
        else
            for _, f in ipairs(gui.fields) do draw_field(draw, f, gui.left, gui.top, gui.ticks) end
            if def.draw_post then call(def.mod, nil, def.draw_post, gui, draw) end
        end
    else
        if def.background ~= false then draw:rect(0, 0, draw.width, draw.height, 0xC0101010) end   -- drawDefaultBackground
        if def.draw then call(def.mod, nil, def.draw, gui, draw) end
        for _, b in ipairs(gui.buttons) do draw_button(draw, b, 0, 0, mx, my) end
        for _, f in ipairs(gui.fields) do draw_field(draw, f, 0, 0, gui.ticks) end
    end
end

-- GuiScreen.mouseClicked: a button under the pointer (actionPerformed; a container's goes to the server as
-- CPacketEnchantItem, Container.enchantItem there), a text field's focus, then the mod's own
-- GuiContainer.renderHoveredToolTip, the mod's own (def.tooltip(gui, stack, mx, my, draw, slot)): after the rest of
-- drawScreen, with the stack under the pointer (nil when none, or an item is held) and its slot (1-based, over the
-- container's slots). true: the mod drew its own (or none), with draw in screen coordinates; a list of lines:
-- renderToolTip with them (a getItemToolTip of its own); nil / false: vanilla's
function G.gui_tooltip(handle, index, stack, mx, my, draw)
    local e = cli[handle]
    if not e or not e.def.tooltip then return nil end
    local ok, r = call(e.def.mod, nil, e.def.tooltip, e.gui, stack, mx, my, draw, index >= 0 and index + 1 or nil)
    if not ok then return nil end
    if type(r) == "table" then
        local lines = {}
        for _, l in ipairs(r) do lines[#lines + 1] = tostring(l) end
        return lines
    end
    return r and true or nil
end

function G.gui_mouse(handle, x, y, button, down)
    local e = cli[handle]
    if not e then return false end
    local def, gui = e.def, e.gui
    local ox, oy = e.container and gui.left or 0, e.container and gui.top or 0
    if down and button == 0 then
        for _, b in ipairs(gui.buttons) do
            if b.visible and b.enabled and x >= ox + b.x and y >= oy + b.y and x < ox + b.x + b.w and y < oy + b.y + b.h then
                S.gui_click_sound()
                if e.container then
                    S.gui_button_press(gui.window, b.id)
                    if def.on_button_client then call(def.mod, nil, def.on_button_client, gui, b.id) end
                elseif def.on_button then call(def.mod, nil, def.on_button, gui, b.id) end
                return true
            end
        end
        local took = false
        for _, f in ipairs(gui.fields) do
            f.focused = x >= ox + f.x and y >= oy + f.y and x < ox + f.x + f.w and y < oy + f.y + f.h
            took = took or f.focused
        end
        if took then return true end
    end
    if def.on_mouse then
        local ok, r = call(def.mod, nil, def.on_mouse, gui, x, y, button, down)
        return ok and r == true
    end
    return false
end

-- GuiTextField.textboxKeyTyped of the focused field (Backspace 14; Esc 1 is left to the screen), then the mod's keys
function G.gui_key(handle, chr, key)
    local e = cli[handle]
    if not e then return false end
    local def, gui = e.def, e.gui
    for _, f in ipairs(gui.fields) do
        if f.focused and key ~= 1 then
            local before = f.text
            if key == 14 then
                -- the last character, whole (its UTF-8 continuation bytes and the byte that leads them)
                local cut = #f.text
                while cut > 0 and f.text:byte(cut) >= 128 and f.text:byte(cut) < 192 do cut = cut - 1 end
                f.text = f.text:sub(1, cut - 1)
            elseif chr ~= "" and chr:byte(1) >= 32 and #f.text + #chr <= f.max and chr ~= "\194\167" then f.text = f.text .. chr end
            if f.text ~= before and def.on_text then call(def.mod, nil, def.on_text, gui, f.id, f.text) end
            return true
        end
    end
    if def.on_key then
        local ok, r = call(def.mod, nil, def.on_key, gui, chr, key)
        return ok and r == true
    end
    return false
end
-- GuiScreen.mouseClickMove: the pointer moved with a button held (on_drag(gui, x, y, button))
function G.gui_drag(handle, x, y, button)
    local e = cli[handle]
    if e and e.def.on_drag then call(e.def.mod, nil, e.def.on_drag, e.gui, x, y, button) end
end
function G.gui_wheel(handle, x, y, notches)
    local e = cli[handle]
    if e and e.def.on_wheel then call(e.def.mod, nil, e.def.on_wheel, e.gui, x, y, notches) end
end

-- for the tests: the client screen's gui of a window, and a server window's ctx
function G.gui_debug(window)
    for h, e in pairs(cli) do if e.gui.window == window then return h, e.gui end end
end
