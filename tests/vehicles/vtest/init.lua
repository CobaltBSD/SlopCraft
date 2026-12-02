-- vtest: the bodies API's checks that need no world run here as the mod loads (a failed assert fails the load, which
-- tests/test_vehicles.c sees); the ones that do run through /vtest <check>, which answers "ok" or what went wrong.
local P = sc.physics
local abs, sqrt = math.abs, math.sqrt
local function near(a, b, eps) return abs(a - b) <= (eps or 1e-9) end

-- ---------------------------------------------------------------- sc.physics without a world

-- quaternions: a yaw of 90 degrees turns south (+z) to west (-x), as an entity of that yaw faces
local qx, qy, qz, qw = P.quat_from_yaw(90)
local x, y, z = P.quat_rotate(qx, qy, qz, qw, 0, 0, 1)
assert(near(x, -1, 1e-9) and near(y, 0, 1e-9) and near(z, 0, 1e-9), "quat_from_yaw(90) turns +z to -x")
local ax, ay, az, aw = P.quat_axis(1, 0, 0, math.pi / 2)
local bx, by, bz, bw = P.quat_mul(ax, ay, az, aw, ax, ay, az, aw)
x, y, z = P.quat_rotate(bx, by, bz, bw, 0, 1, 0)
assert(near(x, 0, 1e-9) and near(y, -1, 1e-9) and near(z, 0, 1e-9), "two quarter turns about x turn +y to -y")

-- a body: the box inertia, the centre of mass, points both ways
local b = P.body{mass = 12, size = {1, 2, 3}, com = {0, 1, 0}, hulls = {{-0.5, 0, -1.5, 0.5, 2, 1.5}}}
assert(near(b.ix, 12 / 12 * (4 + 9)) and near(b.iy, 12 / 12 * (1 + 9)) and near(b.iz, 12 / 12 * (1 + 4)), "a box's inertia")
b:from{x = 10, y = 20, z = 30, qx = qx, qy = qy, qz = qz, qw = qw}
assert(near(b.x, 10) and near(b.y, 21) and near(b.z, 30), "the centre of mass is com above the origin")
local px, py, pz = b:point(0, 0, 2)
assert(near(px, 8, 1e-9) and near(py, 20, 1e-9) and near(pz, 30, 1e-9), "body (0, 0, 2) of a body turned to the west")
local lx, ly, lz = b:local_point(px, py, pz)
assert(near(lx, 0, 1e-9) and near(ly, 0, 1e-9) and near(lz, 2, 1e-9), "local_point undoes point")
local t = {}
b:to(t)
assert(near(t.x, 10, 1e-9) and near(t.y, 20, 1e-9) and near(t.z, 30, 1e-9), "to gives the origin back")

-- free fall: semi-implicit Euler, 100 steps of 0.01 s
local f = P.body{mass = 1, size = {1, 1, 1}}
for _ = 1, 100 do f:integrate(0.01) end
assert(near(f.vy, -9.81, 1e-9), "a second of free fall: -9.81 m/s, got " .. f.vy)
assert(near(f.y, -9.81 * 1e-4 * 5050, 1e-9), "a second of free fall's distance")

-- a push off the centre spins it; a force at the centre does not
local s = P.body{mass = 2, inertia = {1, 1, 1}, gravity = 0, angular_damping = 0}
s:force(0, 0, 10, 1, 0, 0)        -- along z at x = 1: a torque about -y
s:integrate(0.1)
assert(near(s.vz, 0.5, 1e-9) and near(s.wy, -1.0, 1e-9), "a force at an arm: v " .. s.vz .. " w " .. s.wy)
-- spin about a principal axis stays (the gyroscopic term is zero there); the quaternion stays a unit one
local r = P.body{mass = 1, inertia = {1, 2, 3}, gravity = 0, angular_damping = 0}
r.wz = 3
for _ = 1, 1000 do r:integrate(0.005) end
assert(near(r.wz, 3, 1e-9) and near(r.qx * r.qx + r.qy * r.qy + r.qz * r.qz + r.qw * r.qw, 1, 1e-9), "free spin about z")

-- the separating-axis test: two unit boxes overlapping by 0.25 along x, the normal from the first to the second
local A = P.obb_of_box(0, 0, 0, 1, 1, 1, {})
local B = P.obb_of_box(0.75, 0.1, 0.1, 1.75, 0.9, 0.9, {})
local depth, nx, ny, nz = P.sat(A, B, 0)
assert(depth and near(depth, 0.25, 1e-9) and near(nx, 1) and near(ny, 0) and near(nz, 0), "sat: depth and normal")
assert(P.sat(A, P.obb_of_box(1.01, 0, 0, 2, 1, 1, {}), 0) == nil, "sat: apart")
-- a face another whole block covers is not pushed through: east covered (32), so up (the next least) is taken
B = P.obb_of_box(0.75, 0.6, 0.1, 1.75, 1.5, 0.9, {})
depth, nx, ny, nz = P.sat(A, B, 0)
assert(depth and near(nx, 1) and near(depth, 0.25, 1e-9), "sat, nothing covered: east")
depth, nx, ny, nz = P.sat(A, B, 32)
assert(depth and near(ny, 1) and near(depth, 0.4, 1e-9), "sat with a covered face: " .. tostring(ny) .. " " .. tostring(depth))

-- rays over a list of boxes (eight numbers each, as sc.world.collision_boxes gives them)
local rb = P.body{mass = 1, size = {1, 1, 1}}
rb.boxes = {0, 0, 0, 1, 1, 1, 0.6, 0, 0, 1, 0, 1, 2, 1, 0.98, 0}
rb.nb = 2
local d, hx, hy, hz, slip = rb:raycast(0.5, 5, 0.5, 0, -1, 0, 10)
assert(d and near(d, 3, 1e-9) and near(hy, 1) and near(slip, 0.98), "a ray down meets the upper box first")
assert(rb:raycast(0.5, 5, 0.5, 0, 1, 0, 10) == nil, "a ray up meets nothing")

-- ---------------------------------------------------------------- sc.bodies.register

local ok, err = pcall(sc.bodies.register, {})
assert(not ok and tostring(err):find("needs a name"), "a body with no name is refused: " .. tostring(err))
ok, err = pcall(sc.bodies.register, {name = "bad", boxes = {{0, 0, 0}}})
assert(not ok and tostring(err):find("x0, y0, z0, x1, y1, z1"), "a short box is refused: " .. tostring(err))
ok, err = pcall(sc.bodies.register, {name = "bad2", model = {parts = {{name = "a", parent = "b"}}}})
assert(not ok and tostring(err):find("not a part before it"), "an unknown parent is refused: " .. tostring(err))
ok, err = pcall(sc.bodies.register, {name = "bad3", model = {parts = {{name = "a", mesh = {vertices = {0, 0, 0}, triangles = {1, 2, 3}}}}}})
assert(not ok and tostring(err):find("names vertex 2 of 1"), "a face past the vertices is refused: " .. tostring(err))

-- a probe: a box that falls, counts its ticks, keeps a number in its data and syncs two numbers
local PROBE = sc.bodies.register {
    name = "probe",
    boxes = {{-0.5, 0, -1, 0.5, 1, 1}},
    seats = {{0, 1.2, 0}},
    controls = {},
    model = {texture = "probe", parts = {{name = "cube", pivot = {0, 0.5, 0}, mesh = {
        vertices = {-0.5, -0.5, 0, 0.5, -0.5, 0, 0.5, 0.5, 0, -0.5, 0.5, 0}, uvs = {0, 1, 1, 1, 1, 0, 0, 0},
        normals = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1}, quads = {1, 2, 3, 4}}}}},
    on_tick = function(body)
        local st = body.rbody
        if not st then
            st = P.body{mass = 100, size = {1, 1, 2}, com = {0, 0.5, 0}, hulls = {{-0.5, 0, -1, 0.5, 1, 1}}, dimension = body.dimension}
            st:from(body)
            body.rbody = st
        end
        body.data.ticks = (body.data.ticks or 0) + 1
        st:gather(0.05, 0.5, 0)
        for _ = 1, 8 do st:integrate(0.05 / 8); st:collide(6) end
        st:to(body)
        body.sync[1] = body.data.ticks
        body.sync[2] = 42.5
    end,
}
assert(PROBE == "vtest:probe", "register answers the type's name")
-- the same name again is refused, and the message names it (it is made before the refused type is freed)
ok, err = pcall(sc.bodies.register, {name = "probe"})
assert(not ok and tostring(err):find("a body called vtest:probe is already registered", 1, true),
       "a second body of one name is refused: " .. tostring(err))
local found = false
for _, n in ipairs(sc.bodies.types()) do if n == PROBE then found = true end end
assert(found, "sc.bodies.types lists it")
local boxes, seats = sc.bodies.shape("probe")
assert(#boxes == 1 and boxes[1][3] == -1 and #seats == 1 and near(seats[1][2], 1.2, 1e-6), "sc.bodies.shape")

-- ---------------------------------------------------------------- the checks that need a world: /vtest <check>

local checks = {}

-- the block boxes round a stone block on grass: eight numbers each; the stone's faces against the grass below
-- (covered) and the air above (not); ice is slippery
function checks.boxes(ctx)
    local X, Y, Z = 1000, 10, 1000
    for dx = -1, 1 do for dz = -1, 1 do sc.world.set_block(X + dx, Y - 1, Z + dz, "minecraft:stone") end end
    sc.world.set_block(X, Y, Z, "minecraft:stone")
    sc.world.set_block(X + 1, Y, Z, "minecraft:ice")
    local out = {}
    local n = sc.world.collision_boxes(X - 0.5, Y + 0.1, Z - 0.5, X + 1.5, Y + 0.9, Z + 0.5, out)
    if n ~= 2 then return "two boxes expected, got " .. n end
    local stone, ice
    for i = 0, n - 1 do
        if out[i * 8 + 1] == X then stone = i * 8 else ice = i * 8 end
    end
    if not stone or not ice then return "the stone and the ice" end
    if out[stone + 2] ~= Y or out[stone + 5] ~= Y + 1 then return "the stone's box" end
    if abs(out[stone + 7] - 0.6) > 1e-6 then return "stone's slipperiness " .. out[stone + 7] end
    if abs(out[ice + 7] - 0.98) > 1e-6 then return "ice's slipperiness " .. out[ice + 7] end
    local mask = out[stone + 8]
    -- down (1) covered by the stone under it, east (32) by the ice, up (2) open
    if mask % 2 ~= 1 or math.floor(mask / 32) % 2 ~= 1 or math.floor(mask / 2) % 2 ~= 0 then return "the stone's mask " .. mask end
    -- the table is the caller's and is reused: the count is what counts
    local m = sc.world.collision_boxes(X - 0.5, Y + 2, Z - 0.5, X + 0.5, Y + 3, Z + 0.5, out)
    if m ~= 0 then return "air has no box" end
    -- too big a box is refused
    if pcall(sc.world.collision_boxes, 0, 0, 0, 100, 100, 100, out) then return "a 100^3 query was allowed" end
    return "ok"
end

-- liquids: a pool of still water, its surface
function checks.liquids(ctx)
    local X, Y, Z = 1010, 10, 1000
    for dx = 0, 2 do for dz = 0, 2 do
        sc.world.set_block(X + dx, Y - 1, Z + dz, "minecraft:stone")
        sc.world.set_block(X + dx, Y, Z + dz, "minecraft:water")
    end end
    local out = {}
    local n = sc.world.liquids(X, Y, Z, X + 2.9, Y + 0.5, Z + 2.9, out)
    if n ~= 9 then return "nine water blocks, got " .. n end
    if out[5] ~= 1 then return "the kind of water is 1" end
    if abs(out[4] - (Y + 1 - 1 / 9)) > 1e-6 then return "a still water block's surface is 8/9 up: " .. out[4] end
    return "ok"
end

-- entity boxes: a pig beside a probe; the probe's id left out when asked
function checks.entities(ctx)
    local pig = sc.entities.spawn("minecraft:pig", 1020.5, 10, 1000.5)
    local id = sc.bodies.spawn(PROBE, 1022.5, 10, 1000.5, 0)
    local out = {}
    local n = sc.world.entity_boxes(1018, 9, 998, 1026, 13, 1003, out)
    local seen_pig, seen_probe = false, false
    for i = 0, n - 1 do
        if out[i * 10 + 1] == pig.id then seen_pig = out.kind[i + 1] == "living" end
        if out[i * 10 + 1] == id then seen_probe = out.kind[i + 1] == "body" end
    end
    if not seen_pig or not seen_probe then return "the pig and the probe: " .. tostring(seen_pig) .. " " .. tostring(seen_probe) end
    n = sc.world.entity_boxes(1018, 9, 998, 1026, 13, 1003, out, id)
    for i = 0, n - 1 do if out[i * 10 + 1] == id then return "except_id was not left out" end end
    sc.entities.push(pig.id, 0, 5, 0)
    local e = sc.entities.get(pig.id)
    if abs(e.motion_y - 0.25) > 1e-6 then return "push: 5 m/s is 0.25 a tick, got " .. e.motion_y end
    sc.bodies.remove(id)
    sc.entities.kill(pig.id)
    return "ok"
end

-- a probe dropped onto the ground: it falls, lands on the block's top and stays; its data counts ticks
function checks.spawn(ctx)
    for dx = -2, 2 do for dz = -2, 2 do sc.world.set_block(1030 + dx, 9, 1000 + dz, "minecraft:stone") end end
    local id = sc.bodies.spawn(PROBE, 1030.5, 14, 1000.5, 30)
    return ("id %d"):format(id)
end
function checks.probe(ctx)
    local b = sc.bodies.get(tonumber(ctx.args[2]))
    if not b then return "gone" end
    return ("x=%.4f y=%.4f z=%.4f yaw=%.3f ticks=%d sync=%s,%s qw=%.5f"):format(b.x, b.y, b.z, b.yaw, b.data.ticks or -1,
        tostring(b.sync[1]), tostring(b.sync[2]), b.qw)
end

sc.commands.register {
    name = "vtest",
    permission = 2,
    run = function(ctx)
        local c = checks[ctx.args[1] or ""]
        if not c then return "no check " .. tostring(ctx.args[1]) end
        local ok2, res = pcall(c, ctx)
        return ok2 and res or ("error: " .. tostring(res))
    end,
}
