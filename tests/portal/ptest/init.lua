-- The portal suite's mod (tests/test_portal.c copies it into build/tmp/portaltest/mods): sc.portals and sc.regions
-- driven from Lua. /ptest <step> answers a line the C side checks; the asserts here fail the command (an error).

local crossings = {}
sc.on("portal_cross", function(e)
    crossings[#crossings + 1] = ("%d %s %.3f %.3f %.3f"):format(e.portal, e.entity and e.entity.type or "?",
                                                               e.from_x, e.from_y, e.from_z)
end)

local function near(a, b) return math.abs(a - b) < 1e-9 end

sc.commands.register {
    name = "ptest",
    permission = 0,
    run = function(ctx)
        local step = ctx.args[1]
        if step == "add" then
            -- a turned pair: in through a doorway facing west, out of one facing north, twice the size
            local a, b = sc.portals.add { x = 10, y = 202, z = 8.5, facing = "west", width = 1, height = 2, scale = 2,
                                          to = { x = 40.5, y = 203, z = 30, facing = "north" }, pair = true,
                                          tag = "ptest", depth = 4, tint = { 0.25, 0.5, 0.75 } }
            assert(type(a) == "number" and type(b) == "number" and a ~= b, "pair ids")
            local p = sc.portals.get(a)
            assert(p.link == b and sc.portals.get(b).link == a, "linked")
            assert(near(p.width, 1) and near(p.height, 2) and near(p.scale, 2) and p.depth == 4, "sizes")
            assert(near(p.normal[1], -1) and near(p.to.normal[3], -1), "normals")
            local q = sc.portals.get(b)
            assert(near(q.width, 2) and near(q.height, 4) and near(q.scale, 0.5), "the way back is the exit's size")
            -- the centre goes to the centre, a step in goes a scaled step out
            local x, y, z = sc.portals.transform(a, 10, 202, 8.5)
            assert(near(x, 40.5) and near(y, 203) and near(z, 30), "centre")
            local dx, dy, dz = sc.portals.direction(a, 1, 0, 0)
            assert(near(dx, 0) and near(dy, 0) and near(dz, -2), "a step east comes out two steps north")
            local id, t = sc.portals.trace(9, 202, 8.5, 11, 202, 8.5)
            assert(id == a and near(t, 0.5), "trace")
            assert(sc.portals.trace(11, 202, 8.5, 9, 202, 8.5) == nil, "one-sided")
            local m = sc.portals.add { x = 0, y = 210, z = 0, facing = "up", width = 2, height = 2, mirror = true,
                                       tag = "ptest-mirror" }
            assert(sc.portals.get(m).mirror, "mirror")
            local r = sc.regions.add { min = { 0, 200, 40 }, max = { 8, 210, 48 }, gravity = -1, tag = "ptest" }
            assert(sc.regions.at(4, 205, 44).id == r and sc.regions.at(4, 205, 49) == nil, "region")
            assert(near(sc.regions.get(r).roll, 180), "upside down rolls over")
            return ("%d %d %d %d"):format(a, b, m, r)
        elseif step == "set" then
            local id = tonumber(ctx.args[2])
            sc.portals.set(id, { depth = 2, visible = false })
            local p = sc.portals.get(id)
            assert(p.depth == 2 and not p.visible and p.players, "set keeps what it is not given")
            sc.portals.set(id, { visible = true, depth = 4 })
            return "ok"
        elseif step == "list" then
            return ("%d %d %d"):format(#sc.portals.list(), #sc.portals.list(nil, "ptest"), #sc.regions.list())
        elseif step == "crossings" then
            return table.concat(crossings, ";")
        -- portals into other dimensions (tests/portal/cross.txt, in the game: the server has its three worlds there)
        elseif step == "where" then
            local pl = sc.players.get(ctx.player)
            return ("where dim=%d x=%.3f y=%.3f z=%.3f yaw=%.1f pitch=%.1f"):format(ctx.dimension, ctx.x, ctx.y,
                ctx.z, pl.yaw % 360, pl.pitch)
        elseif step == "xlist" then
            -- every dimension's portals, each as dim:id>exit's dimension:link
            local out = {}
            for _, d in ipairs({ 0, -1, 1 }) do
                for _, p in ipairs(sc.portals.list(d)) do
                    out[#out + 1] = ("%d:%d>%d:%d"):format(d, p.id, p.to.dimension, p.link or 0)
                end
            end
            return "xlist " .. (#out > 0 and table.concat(out, " ") or "none")
        elseif step == "xcheck" then
            -- the first pair out of this dimension: its halves name each other across the two worlds, the way
            -- back is the exit turned round, and trace says where the entrance leads
            for _, p in ipairs(sc.portals.list(ctx.dimension)) do
                if p.to.dimension ~= p.dimension and p.link then
                    assert(sc.portals.get(p.link) == nil or sc.portals.get(p.link).id ~= nil, "get in this world")
                    local q = sc.portals.get(p.link, p.to.dimension)
                    assert(q and q.dimension == p.to.dimension and q.to.dimension == p.dimension, "the way back's worlds")
                    assert(q.link == p.id, "the way back's link")
                    assert(near(q.x, p.to.x) and near(q.y, p.to.y) and near(q.z, p.to.z), "its entrance is the exit")
                    assert(near(q.to.x, p.x) and near(q.to.y, p.y) and near(q.to.z, p.z), "its exit is the entrance")
                    local n = p.normal
                    local id, t, d = sc.portals.trace(p.x + n[1], p.y + n[2], p.z + n[3], p.x - n[1], p.y - n[2],
                                                      p.z - n[3], p.dimension)
                    assert(id == p.id and near(t, 0.5) and d == p.to.dimension, "trace names the far dimension")
                    local x, y, z = sc.portals.transform(p.id, p.x, p.y, p.z, p.dimension)
                    assert(near(x, p.to.x) and near(y, p.to.y) and near(z, p.to.z), "the centre goes to the exit's")
                    return ("xcheck ok %d:%d %d:%d"):format(p.dimension, p.id, q.dimension, q.id)
                end
            end
            return "xcheck none"
        elseif step == "xremove" then
            -- one end of the first pair out of this dimension goes: the other is left with no link
            for _, p in ipairs(sc.portals.list(ctx.dimension)) do
                if p.to.dimension ~= p.dimension and p.link then
                    assert(sc.portals.remove(p.id, p.dimension), "removed")
                    local q = sc.portals.get(p.link, p.to.dimension)
                    assert(q and q.link == nil and q.to.dimension == p.dimension, "the other end is unlinked")
                    return ("xremove ok %d:%d"):format(p.dimension, p.id)
                end
            end
            return "xremove none"
        elseif step == "throw" then
            -- an item put down at x y z and sent off at vx vy vz
            local a = {}
            for i = 2, 7 do a[#a + 1] = tonumber(ctx.args[i]) end
            sc.world.drop_item(a[1], a[2], a[3], "minecraft:stick", 1, ctx.dimension)
            local n = 0
            for _, e in ipairs(sc.entities.near(a[1], a[2], a[3], 1.5, "minecraft:item", ctx.dimension)) do
                sc.entities.set_motion(e.id, a[4], a[5], a[6], ctx.dimension)
                n = n + 1
            end
            return ("throw %d"):format(n)
        elseif step == "items" then
            -- the items within 6 blocks of x y z in a dimension
            local d = tonumber(ctx.args[5])
            local es = sc.entities.near(tonumber(ctx.args[2]), tonumber(ctx.args[3]), tonumber(ctx.args[4]), 6,
                                        "minecraft:item", d)
            local e = es[1]
            return ("items dim=%d n=%d%s"):format(d, #es, e and (" x=%.2f y=%.2f z=%.2f"):format(e.x, e.y, e.z) or "")
        elseif step == "clear" then
            local mirror = sc.portals.list(nil, "ptest-mirror")[1]
            assert(sc.portals.remove(mirror.id) and not sc.portals.remove(mirror.id), "remove once")
            return tostring(sc.portals.clear(nil, "ptest"))
        end
        return false
    end,
}
