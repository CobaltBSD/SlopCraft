-- tests/run.sh fluidmix, the Lua half of java/testmods/fluidmix: one FluidRegistry, one universal bucket and one event
-- bus for both front ends. This mod registers "lfluid" with a bucket (the Forge mod has enabled the universal bucket
-- and registered "jfluid" with one); every FluidEvent it hears is logged ("fluidmixlua: heard <kind> <fluid> <amount>
-- <event amount> <x> <y> <z> tank=<lua|nil> tag=<mark>"), and at the server's tick 40 it checks (d) - the Java fluid
-- seen from Lua - and the universal bucket from its side ("fluidmixlua: ok <what>" / "fluidmixlua: bad <what> ..."),
-- then fills and drains a tank of its own tied to a tile at (5, 70, 5): the Forge mod's handler hears those.
local ticks, mytank = 0, nil

sc.fluids.register {
    name = "lfluid", density = 1200, viscosity = 1000, temperature = 320, luminosity = 6,
    color = 0xFF40FF40, bucket = true,
}

local function check(ok, what, details)
    if ok then sc.log('fluidmixlua: ok ' .. what) else sc.log('fluidmixlua: bad ' .. what .. ' ' .. tostring(details)) end
end

local function heard(kind)
    return function(e)
        local fs = e.fluid
        sc.log('fluidmixlua: heard ' .. kind .. ' ' .. (fs and fs.fluid.name or '-') .. ' ' .. (fs and fs.amount or 0) .. ' '
            .. tostring(e.amount) .. ' ' .. e.x .. ' ' .. e.y .. ' ' .. e.z .. ' tank='
            .. (e.tank == nil and 'nil' or (e.tank == mytank and 'lua' or 'other'))
            .. ' tag=' .. tostring(fs and fs.tag and fs.tag.mark))
    end
end
sc.on('fluid_filling', heard('filling'))
sc.on('fluid_draining', heard('draining'))

local function contained(stack)
    local c = stack and sc.fluids.util.get_fluid_contained(stack)
    return c and (c.fluid.name .. ' ' .. c.amount) or 'nothing'
end

local function checks()
    -- (d) the Forge mod's fluid, from Lua
    local jf = sc.fluids.get('jfluid')
    check(jf ~= nil, 'd.get', 'sc.fluids.get("jfluid") is nil')
    if not jf then return end
    check(jf.density == 1500 and jf.temperature == 350, 'd.properties', tostring(jf.density) .. ' ' .. tostring(jf.temperature))
    check(sc.fluids.is_registered('jfluid') and sc.fluids.id(jf) > 2, 'd.registered', sc.fluids.id(jf))
    check(sc.fluids.has_bucket('jfluid'), 'd.hasBucket', 'no bucket')
    local t = sc.fluids.tank(4000)
    local n = t:fill(sc.fluids.stack('jfluid', 1500), true)
    check(n == 1500 and t:fluid() and t:fluid().fluid.name == 'jfluid', 'd.tank', n)
    local b = sc.fluids.bucket_item('jfluid')
    check(b and contained(b) == 'jfluid 1000', 'd.getFluidContained', b and contained(b) or 'no filled bucket')

    -- (b) the one universal bucket, from Lua
    check(sc.fluids.universal_bucket_enabled(), 'b.enabled', 'universal_bucket_enabled false')
    for _, name in ipairs({ 'jfluid', 'lfluid' }) do
        local fb = sc.fluids.bucket_item(name)
        check(fb and fb.item == 'forge:bucketfilled' and contained(fb) == name .. ' 1000', 'b.bucketItem.' .. name,
              fb and (tostring(fb.item) .. ' ' .. contained(fb)) or 'nil')
        local h = sc.fluids.util.get_fluid_handler({ item = 'forge:bucketfilled', count = 1, damage = 0 })
        local got = h and h:fill(sc.fluids.stack(name, 1000), true) or -1
        local c = h and h:container()
        check(got == 1000 and c and contained(c) == name .. ' 1000', 'b.fill.' .. name, got .. ' ' .. (c and contained(c) or '-'))
    end

    -- (a) a tank tied to a tile: FluidTank's FluidFillingEvent / FluidDrainingEvent, heard by the Forge mod
    mytank = sc.fluids.tank(4000):set_tile({ x = 5, y = 70, z = 5, dimension = 0 })
    mytank:fill(sc.fluids.stack('lfluid', 500, { mark = 'luatag' }), true)
    mytank:drain(200, true)
    sc.log('fluidmixlua: tank done')
    -- (e) the Forge mod's colour handlers on vanilla's lily pad and leather boots, in place of vanilla's own
    local lily, boots = sc.colors.block_multiplier('minecraft:waterlily', 0, 0), sc.colors.item_multiplier('minecraft:leather_boots', 0, 0)
    check(lily == 0x123456, 'e.blockColor', string.format('%x', lily or -2))
    check(boots == 0x0A0B0C, 'e.itemColor', string.format('%x', boots or -2))
    check(sc.colors.item_multiplier('minecraft:leather_helmet', 0, 0) == 10511680 and
          sc.colors.block_multiplier('minecraft:waterlily', 0, 1) == -1, 'e.vanilla', 'the helmet or tint 1')
end

sc.on('server_tick', function(e)
    if e.phase ~= 'end' then return end
    ticks = ticks + 1
    if ticks == 40 then
        local ok, err = pcall(checks)
        if not ok then sc.log('fluidmixlua: bad error ' .. tostring(err)) end
    end
end)
