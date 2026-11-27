-- Vehicles: a sedan, a pickup truck, a go-kart and a light propeller plane, driven and flown as rigid bodies.
--
-- What it shows of the API (manual ch. 19, "Bodies and vehicles"):
--   sc.bodies.register   entity types of the mod's own kind with a full orientation (a quaternion), oriented boxes
--                        that players stand on and bump into, meshes built in code and drawn through the engine's
--                        model parts, seats that right-click mounts and sneaking leaves, a camera that turns with the
--                        vehicle (roll and pitch in the cockpit), key bindings whose state the driver's client sends
--                        to the server every tick, and the state sync that has every client draw them smoothly
--   sc.physics           the rigid body (mass, inertia tensor, centre of mass), the world gathered once a tick
--                        (block boxes with their slipperiness, liquids), rays, box contacts against blocks, other
--                        vehicles and entities, buoyancy
--   the rest             items that place them, a creative tab and recipes, a HUD, a command for scripts and tests
--
-- The physics, all of it here in Lua (LuaJIT), run on the server in 8 fixed sub-steps a tick (more when fast):
--   wheels     a ray per wheel down the suspension's axis; a spring and a damper (bump and rebound) with a bump
--              stop; a tyre with a slip ratio from the wheel's own spin and a slip angle, each through a
--              Pacejka "magic formula" curve, combined in a friction ellipse, scaled by the block's grip (ice is
--              ice); the wheel's spin integrated from the drive, brake and tyre torques without overshooting zero
--              slip; rolling resistance
--   driveline  an engine torque curve with idle, a rev limiter and engine braking; a torque converter (a kart's
--              centrifugal clutch) for pulling away; an automatic gearbox with shift times, or manual (G toggles,
--              R / V shift); an open differential (a kart's solid axle); brakes with a front bias and ABS;
--              a handbrake on the rear wheels; Ackermann steering, slower at speed
--   air        drag and a little downforce on the cars; on the plane each wing panel, the tail halves and the fin
--              are surfaces with their own airflow (the body's velocity plus its spin at the panel): lift and drag
--              from the angle of attack with a stall (the lift curve breaks past 15 degrees and goes over to a flat
--              plate's), induced drag, ailerons, elevator and rudder as changes of their surfaces' angle; a
--              propeller's thrust from the throttle and the engine's power; nose-wheel steering and wheel brakes
--   contacts   the hulls (oriented boxes) against the blocks round them, against other vehicles and against
--              players and mobs (pushed, and hurt when hit fast); impacts damage the vehicle
--   water      sample points under the hull float it; a car's cabin floods and it sinks, the plane floats longer
--
-- Multiplayer: the server is the only authority. The driver's client sends its controls (vanilla's steering input
-- and this mod's key bindings) every tick; the server simulates; every client that tracks a vehicle gets its state
-- every tick (position, orientation, velocities and up to 32 numbers: wheel compression and spin, engine speed,
-- gear, control surfaces) and draws it a tick behind, between the last two states - smooth whatever the frame rate.
-- Client-side prediction would hide the round trip from the driver, but a vehicle's state is far more than a
-- player's (wheel spin, gear, engine, contacts) and two simulations of it never agree for long; on a LAN or a local
-- server the round trip is a tick or two, which the interpolation already spends. A vanilla client is never sent a
-- vehicle (they are SlopCraft-only entities), so it sees nothing rather than something it cannot draw.
--
-- Controls: right-click a vehicle to get in (more seats: more riders), sneak to get out. The movement keys drive
-- (W throttle, S brake and reverse, A / D steer, Space handbrake) and fly (W / S pitch, A / D roll, Space wheel
-- brakes); this mod's bindings (Options, Controls, "Vehicles"): R / V throttle up and down (the plane) or shift up and
-- down (a manual gearbox), Z / X rudder, G the gearbox's mode. F5 changes the view as ever: the chase camera, or the
-- cockpit.
--
-- The models and textures are this mod's own: the meshes are built below, the textures drawn by
-- make_textures.py (make example-mods runs it).

local PH = sc.physics
local sqrt, abs, min, max, floor = math.sqrt, math.abs, math.min, math.max, math.floor
local sin, cos, atan, atan2, pi = math.sin, math.cos, math.atan, math.atan2, math.pi
local DT = 0.05
local RHO = 1.225

local function clamp(v, a, b) return v < a and a or (v > b and b or v) end
local function approach(v, target, step) if v < target then return min(target, v + step) end return max(target, v - step) end
local function sign(v) return v > 0 and 1 or (v < 0 and -1 or 0) end

-- ---------------------------------------------------------------- key bindings

local function key(name, k)
    local ok, b = pcall(sc.keys.register, {name = "key.vehicles." .. name, category = "key.categories.vehicles", key = k})
    return ok and b or nil
end
local KEYS = {up = key("up", "R"), down = key("down", "V"), yaw_left = key("yaw_left", "Z"), yaw_right = key("yaw_right", "X"),
              gearbox = key("gearbox", "G")}
local CONTROLS = {}
for k, v in pairs(KEYS) do CONTROLS[k] = v end

-- ---------------------------------------------------------------- meshes
-- A mesh is what sc.bodies' model parts take: flat vertex, uv and normal arrays and 1-based quads / triangles.
-- Every face gets vertices of its own (a face has one normal; a cylinder's sides share theirs, shaded smooth).
-- The texture is one 128 x 128 atlas of 16 x 16 cells (make_textures.py); a face takes a whole cell.

local CELL = {tyre = 0, tread = 1, rim = 2, chrome = 3, trim = 4, glass = 5, headlight = 6, taillight = 7, interior = 8,
              seat = 9, plate = 10, grille = 11, wood = 12, white = 13, red = 14, yellow = 15, blue = 16, crimson = 17,
              green = 18, orange = 19, alu = 20, metal = 21, dash = 22, rubber = 23, win_red = 24, win_blue = 25,
              win_white = 26, win_yellow = 27, door_red = 28, door_blue = 29, planks = 30, canvas = 31, reg = 32,
              prop_tip = 33, exhaust = 34, indicator = 35, disc = 36, tube = 37, strap = 38, carbon = 39}

local function cell_uv(c)
    local cx, cy = c % 8, floor(c / 8)
    return (cx * 16 + 0.5) / 128, (cy * 16 + 0.5) / 128, (cx * 16 + 15.5) / 128, (cy * 16 + 15.5) / 128
end

local Mesh = {}
Mesh.__index = Mesh
local function new_mesh() return setmetatable({vertices = {}, uvs = {}, normals = {}, quads = {}, triangles = {}, nv = 0}, Mesh) end

function Mesh:vert(x, y, z, u, v, nx, ny, nz)
    local n = self.nv + 1
    self.nv = n
    local V, U, N = self.vertices, self.uvs, self.normals
    V[n * 3 - 2], V[n * 3 - 1], V[n * 3] = x, y, z
    U[n * 2 - 1], U[n * 2] = u, v
    N[n * 3 - 2], N[n * 3 - 1], N[n * 3] = nx, ny, nz
    return n
end

-- Newell's normal of a polygon given counter-clockwise as seen from outside: it points outside
local function newell(p)
    local nx, ny, nz = 0, 0, 0
    for i = 1, #p do
        local a, b = p[i], p[i % #p + 1]
        nx = nx + (a[2] - b[2]) * (a[3] + b[3])
        ny = ny + (a[3] - b[3]) * (a[1] + b[1])
        nz = nz + (a[1] - b[1]) * (a[2] + b[2])
    end
    local l = sqrt(nx * nx + ny * ny + nz * nz)
    if l < 1e-12 then return 0, 1, 0 end
    return nx / l, ny / l, nz / l
end

-- a quad, its corners as the viewer outside sees them: bottom left, bottom right, top right, top left
function Mesh:quad(a, b, c, d, cell, nx, ny, nz)
    if not nx then nx, ny, nz = newell({a, b, c, d}) end
    local u0, v0, u1, v1 = cell_uv(cell)
    local i1 = self:vert(a[1], a[2], a[3], u0, v1, nx, ny, nz)
    local i2 = self:vert(b[1], b[2], b[3], u1, v1, nx, ny, nz)
    local i3 = self:vert(c[1], c[2], c[3], u1, v0, nx, ny, nz)
    local i4 = self:vert(d[1], d[2], d[3], u0, v0, nx, ny, nz)
    local q = self.quads
    q[#q + 1], q[#q + 2], q[#q + 3], q[#q + 4] = i1, i2, i3, i4
end

-- A hexahedron from 8 corners p[1 + xi + 2 yi + 4 zi] (xi 1: left, +x; yi 1: top; zi 1: front, +z), each face a
-- cell of its own (cells.left/right/top/bottom/front/back, false for none) or all one cell.
local FACES = {
    front = {{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}},
    back = {{1, 0, 0}, {0, 0, 0}, {0, 1, 0}, {1, 1, 0}},
    left = {{1, 0, 1}, {1, 0, 0}, {1, 1, 0}, {1, 1, 1}},
    right = {{0, 0, 0}, {0, 0, 1}, {0, 1, 1}, {0, 1, 0}},
    top = {{1, 1, 0}, {0, 1, 0}, {0, 1, 1}, {1, 1, 1}},
    bottom = {{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}},
}
local FACE_ORDER = {"front", "back", "left", "right", "top", "bottom"}
local function hexa(m, p, cells)
    local cx, cy, cz = 0, 0, 0
    for i = 1, 8 do cx, cy, cz = cx + p[i][1] / 8, cy + p[i][2] / 8, cz + p[i][3] / 8 end
    for _, f in ipairs(FACE_ORDER) do
        local c = cells
        if type(cells) == "table" then c = cells[f]; if c == nil then c = cells.all end end
        if c then
            local q = {}
            for k = 1, 4 do local b = FACES[f][k]; q[k] = p[1 + b[1] + 2 * b[2] + 4 * b[3]] end
            local nx, ny, nz = newell(q)
            local mx, my, mz = (q[1][1] + q[3][1]) / 2, (q[1][2] + q[3][2]) / 2, (q[1][3] + q[3][3]) / 2
            if (mx - cx) * nx + (my - cy) * ny + (mz - cz) * nz < 0 then
                -- a face given the wrong way round still faces out
                q = {q[2], q[1], q[4], q[3]}
                nx, ny, nz = -nx, -ny, -nz
            end
            m:quad(q[1], q[2], q[3], q[4], c, nx, ny, nz)
        end
    end
end
-- the corners of a box, and of a loft between two cross-sections along z (back at z0, front at z1) or along y
local function box8(x0, y0, z0, x1, y1, z1)
    local p = {}
    for zi = 0, 1 do for yi = 0, 1 do for xi = 0, 1 do
        p[1 + xi + 2 * yi + 4 * zi] = {xi == 1 and max(x0, x1) or min(x0, x1), yi == 1 and max(y0, y1) or min(y0, y1), zi == 1 and max(z0, z1) or min(z0, z1)}
    end end end
    return p
end
local function loftz(z0, xl0, xr0, yb0, yt0, z1, xl1, xr1, yb1, yt1)
    local p = {}
    for zi = 0, 1 do for yi = 0, 1 do for xi = 0, 1 do
        local z = zi == 1 and z1 or z0
        local xl, xr = zi == 1 and xl1 or xl0, zi == 1 and xr1 or xr0
        local yb, yt = zi == 1 and yb1 or yb0, zi == 1 and yt1 or yt0
        p[1 + xi + 2 * yi + 4 * zi] = {xi == 1 and xl or xr, yi == 1 and yt or yb, z}
    end end end
    return p
end
local function lofty(y0, xl0, xr0, zb0, zf0, y1, xl1, xr1, zb1, zf1)
    local p = {}
    for zi = 0, 1 do for yi = 0, 1 do for xi = 0, 1 do
        local y = yi == 1 and y1 or y0
        local xl, xr = yi == 1 and xl1 or xl0, yi == 1 and xr1 or xr0
        local zb, zf = yi == 1 and zb1 or zb0, yi == 1 and zf1 or zf0
        p[1 + xi + 2 * yi + 4 * zi] = {xi == 1 and xl or xr, y, zi == 1 and zf or zb}
    end end end
    return p
end
local function box(m, x0, y0, z0, x1, y1, z1, cells) hexa(m, box8(x0, y0, z0, x1, y1, z1), cells) end

-- a cylinder (or a cone: r0 at the -axis end, r1 at the +axis end) round centre c along axis "x", "y" or "z";
-- caps: cell at the +axis end (cap1) and the -axis end (cap0), false for none
local AXES = {x = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, y = {{0, 1, 0}, {0, 0, 1}, {1, 0, 0}}, z = {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}}}
local function cylinder(m, axis, cx, cy, cz, r0, r1, h, segs, side, cap1, cap0)
    local A = AXES[axis]
    local a, u, v = A[1], A[2], A[3]
    local function pt(r, t, s)
        local cu, sv = cos(t) * r, sin(t) * r
        return {cx + a[1] * s + u[1] * cu + v[1] * sv, cy + a[2] * s + u[2] * cu + v[2] * sv, cz + a[3] * s + u[3] * cu + v[3] * sv}
    end
    local slope = (r0 - r1) / (2 * h)
    for i = 0, segs - 1 do
        local t0, t1 = i / segs * 2 * pi, (i + 1) / segs * 2 * pi
        if side then
            -- the side's normals radial (and tilted for a cone), so it shades round
            local u0, v0, u1, v1 = cell_uv(side)
            local function nrm(t)
                local x, y, z = u[1] * cos(t) + v[1] * sin(t) + a[1] * slope, u[2] * cos(t) + v[2] * sin(t) + a[2] * slope,
                                u[3] * cos(t) + v[3] * sin(t) + a[3] * slope
                local l = sqrt(x * x + y * y + z * z)
                return x / l, y / l, z / l
            end
            local p1, p2, p3, p4 = pt(r0, t0, -h), pt(r0, t1, -h), pt(r1, t1, h), pt(r1, t0, h)
            local i1 = m:vert(p1[1], p1[2], p1[3], u0, v1, nrm(t0))
            local i2 = m:vert(p2[1], p2[2], p2[3], u1, v1, nrm(t1))
            local i3 = m:vert(p3[1], p3[2], p3[3], u1, v0, nrm(t1))
            local i4 = m:vert(p4[1], p4[2], p4[3], u0, v0, nrm(t0))
            local q = m.quads
            q[#q + 1], q[#q + 2], q[#q + 3], q[#q + 4] = i1, i2, i3, i4
        end
        for e = 0, 1 do
            local cap = e == 1 and cap1 or cap0
            local r = e == 1 and r1 or r0
            if cap and r > 0 then
                local s = e == 1 and h or -h
                local sg = e == 1 and 1 or -1
                local u0, v0, u1, v1 = cell_uv(cap)
                local uc, vc, hu, hv = (u0 + u1) / 2, (v0 + v1) / 2, (u1 - u0) / 2, (v1 - v0) / 2
                local c0 = m:vert(cx + a[1] * s, cy + a[2] * s, cz + a[3] * s, uc, vc, a[1] * sg, a[2] * sg, a[3] * sg)
                local p1, p2 = pt(r, t0, s), pt(r, t1, s)
                local i1 = m:vert(p1[1], p1[2], p1[3], uc + cos(t0) * hu, vc + sin(t0) * hv, a[1] * sg, a[2] * sg, a[3] * sg)
                local i2 = m:vert(p2[1], p2[2], p2[3], uc + cos(t1) * hu, vc + sin(t1) * hv, a[1] * sg, a[2] * sg, a[3] * sg)
                local tr = m.triangles
                tr[#tr + 1], tr[#tr + 2], tr[#tr + 3] = c0, i1, i2
            end
        end
    end
end

-- a flat panel on a face (a light, a plate, a grille), a hair in front of it: corners as the viewer sees them
local function panel(m, cell, nx, ny, nz, a, b, c, d)
    local e = 0.004
    local function o(p) return {p[1] + nx * e, p[2] + ny * e, p[3] + nz * e} end
    m:quad(o(a), o(b), o(c), o(d), cell, nx, ny, nz)
end
-- a panel on the front (+z) or back (-z) face at z, from x0..x1 (viewer's left to right as given), y0..y1
local function front_panel(m, cell, z, x0, x1, y0, y1)
    panel(m, cell, 0, 0, 1, {-x0, y0, z}, {-x1, y0, z}, {-x1, y1, z}, {-x0, y1, z})
end
local function back_panel(m, cell, z, x0, x1, y0, y1)
    panel(m, cell, 0, 0, -1, {x0, y0, z}, {x1, y0, z}, {x1, y1, z}, {x0, y1, z})
end
-- a panel on a side face at x (left side: x > 0, seen from +x), from z0 (front) to z1, y0..y1
local function side_panel(m, cell, x, zf, zb, y0, y1)
    if x > 0 then panel(m, cell, 1, 0, 0, {x, y0, zf}, {x, y0, zb}, {x, y1, zb}, {x, y1, zf})
    else panel(m, cell, -1, 0, 0, {x, y0, zb}, {x, y0, zf}, {x, y1, zf}, {x, y1, zb}) end
end

-- a wheel about its own centre: the tread, the rim on the outer side (+x for a left wheel), the sidewall inside
local function wheel_mesh(r, w, outer, rim, segs)
    local m = new_mesh()
    cylinder(m, "x", 0, 0, 0, r, r, w / 2, segs or 16, CELL.tread, outer > 0 and (rim or CELL.rim) or CELL.tyre, outer > 0 and CELL.tyre or (rim or CELL.rim))
    return m
end
local function steering_wheel_mesh(r)
    local m = new_mesh()
    cylinder(m, "z", 0, 0, 0, r, r, 0.02, 12, CELL.rubber, CELL.trim, CELL.trim)
    box(m, -0.015, -r, -0.03, 0.015, r, 0.0, CELL.trim)
    return m
end

-- ---------------------------------------------------------------- the vehicles
-- Body coordinates: x left, y up, z forward, about the entity's position, which is on the ground under the vehicle.
-- Masses kg, lengths m, torques N m, spring rates N/m, dampers N s/m.

local SPECS, SPEC_BY_TYPE = {}, {}

-- the wheel a spec lists, with the vehicle's defaults filled in; anchor is where the suspension's ray starts, set so
-- that the vehicle at rest sits on its tyres with its static sag
local function wheels(spec, list)
    local n = #list
    local corner = spec.mass / n
    for i, w in ipairs(list) do
        for k, v in pairs(spec.wheel) do if w[k] == nil then w[k] = v end end
        w.inertia = w.inertia or 0.7 * w.mass_w * w.radius * w.radius
        local sag = corner * 9.81 * (w.load or 1) / w.k
        w.anchor = w.radius + w.rest - sag
        w.index = i
    end
    spec.wheels = list
    return list
end

-- the parts of a model: one mesh at the body's origin, the wheels and the moving parts each at its own pivot
local function model(spec, parts, animate)
    local list = {{name = "body", mesh = parts.body}}
    for _, w in ipairs(spec.wheels) do
        list[#list + 1] = {name = w.name, pivot = {w.x, w.radius, w.z}, mesh = wheel_mesh(w.radius, w.width, w.x > 0 and 1 or -1, w.rim)}
    end
    for _, p in ipairs(parts) do list[#list + 1] = p end
    return {texture = "vehicles", parts = list, animate = animate}
end

-- ---------------------------------------------- the sedan: front-engined, rear-wheel drive, a six-speed automatic
SPECS.car = {
    name = "car", display = "Ferro Sedan", kind = "car",
    mass = 1350, inertia = {2100, 2400, 520}, com = {0, 0.52, 0.12},
    hulls = {{-0.88, 0.28, -2.25, 0.88, 0.92, 2.25}, {-0.82, 0.92, -1.35, 0.82, 1.62, 0.92}},
    seats = {{0.39, 1.38, -0.05, exit = {1.75, 0, -0.05}}, {-0.39, 1.38, -0.05, exit = {-1.75, 0, -0.05}},
             {0.39, 1.36, -0.95, exit = {1.75, 0, -0.95}}, {-0.39, 1.36, -0.95, exit = {-1.75, 0, -0.95}}},
    camera = {first = "full", third = "yaw", distance = 6.5},
    wheel = {radius = 0.32, width = 0.21, rest = 0.26, travel = 0.16, k = 36000, bump = 2600, rebound = 3400,
             mass_w = 22, mu = 1.0, crr = 0.013},
    engine = {idle = 800, redline = 6600, inertia = 0.22, brake = 0.012, stall = 2400,
              curve = {{0, 80}, {800, 135}, {1800, 170}, {3000, 192}, {4200, 200}, {5200, 194}, {6000, 180}, {6600, 160}, {7200, 120}}},
    gearbox = {ratios = {3.60, 2.19, 1.41, 1.00, 0.83, 0.69}, reverse = 3.30, final = 3.70, efficiency = 0.90, shift = 0.25},
    brakes = {torque = 6400, front = 0.66, handbrake = 2600, abs = true, tc = true},
    steer = {max = 0.62, rate = 2.4, falloff = 22},
    aero = {cda = 0.64, cla = 0.10, y = 0.70},
    float = {volume = 7.0, flood = 0.05},
    health = 100,
    sync_wheels = 4,
}
wheels(SPECS.car, {
    {name = "wheel_fl", x = 0.77, z = 1.36, steer = true, front = true},
    {name = "wheel_fr", x = -0.77, z = 1.36, steer = true, front = true},
    {name = "wheel_rl", x = 0.77, z = -1.36, drive = true, handbrake = true},
    {name = "wheel_rr", x = -0.77, z = -1.36, drive = true, handbrake = true},
})

local function car_model(spec)
    local m = new_mesh()
    local P, D, W = CELL.crimson, CELL.door_red, CELL.win_red
    -- underbody, bumpers and the body in five lengths: nose, front arch, doors, rear arch, tail
    box(m, -0.84, 0.26, -2.18, 0.84, 0.30, 2.18, {all = CELL.trim, top = false})
    box(m, -0.86, 0.30, 1.80, 0.86, 0.50, 2.27, CELL.trim)
    hexa(m, loftz(1.80, 0.88, -0.88, 0.50, 0.90, 2.25, 0.84, -0.84, 0.50, 0.78), {left = P, right = P, top = P, front = P, back = false, bottom = false})
    hexa(m, loftz(0.92, 0.88, -0.88, 0.70, 0.92, 1.80, 0.88, -0.88, 0.70, 0.90), {left = P, right = P, top = P, bottom = CELL.trim, front = false, back = false})
    hexa(m, box8(-0.88, 0.30, 0.0, 0.88, 0.92, 0.92), {left = D, right = D, top = P, front = CELL.trim, back = false, bottom = false})
    hexa(m, box8(-0.88, 0.30, -0.92, 0.88, 0.92, 0.0), {left = D, right = D, top = P, back = CELL.trim, front = false, bottom = false})
    hexa(m, loftz(-1.80, 0.88, -0.88, 0.70, 0.92, -0.92, 0.88, -0.88, 0.70, 0.92), {left = P, right = P, top = P, bottom = CELL.trim, front = false, back = false})
    box(m, -0.86, 0.30, -2.27, 0.86, 0.50, -1.80, CELL.trim)
    hexa(m, loftz(-2.22, 0.86, -0.86, 0.50, 0.88, -1.80, 0.88, -0.88, 0.50, 0.92), {left = P, right = P, top = P, back = P, front = false, bottom = false})
    -- the greenhouse: windscreen, rear window, side windows, roof
    hexa(m, lofty(0.92, 0.84, -0.84, -1.40, 0.95, 1.64, 0.71, -0.71, -0.88, 0.18), {front = W, back = W, left = W, right = W, top = P, bottom = false})
    -- the face: head lights, grille, plate; the tail: lights and plate
    front_panel(m, CELL.headlight, 2.25, -0.82, -0.54, 0.60, 0.74)
    front_panel(m, CELL.headlight, 2.25, 0.54, 0.82, 0.60, 0.74)
    front_panel(m, CELL.grille, 2.25, -0.40, 0.40, 0.56, 0.74)
    front_panel(m, CELL.plate, 2.27, -0.26, 0.26, 0.34, 0.46)
    back_panel(m, CELL.taillight, -2.22, -0.84, -0.52, 0.66, 0.80)
    back_panel(m, CELL.taillight, -2.22, 0.52, 0.84, 0.66, 0.80)
    back_panel(m, CELL.plate, -2.27, -0.26, 0.26, 0.34, 0.46)
    for _, s in ipairs({1, -1}) do
        side_panel(m, CELL.indicator, 0.89 * s, 1.70, 1.62, 0.78, 0.84)
        box(m, 0.88 * s, 0.98, 0.70, (0.88 + 0.14) * s, 1.08, 0.82, {all = P, back = CELL.chrome})   -- mirrors
    end
    -- inside: seats, the dashboard with its gauges, a bench behind
    for _, s in ipairs({1, -1}) do
        box(m, 0.14 * s, 0.30, -0.30, 0.64 * s, 0.44, 0.22, CELL.seat)
        hexa(m, loftz(-0.42, 0.64 * s, 0.14 * s, 0.44, 1.12, -0.30, 0.64 * s, 0.14 * s, 0.44, 1.10), CELL.seat)
    end
    box(m, -0.70, 0.30, -1.26, 0.70, 0.44, -0.72, CELL.seat)
    box(m, -0.70, 0.44, -1.38, 0.70, 1.06, -1.26, CELL.seat)
    box(m, -0.82, 0.70, 0.62, 0.82, 0.92, 0.95, {all = CELL.trim, back = CELL.dash})
    box(m, -0.86, 0.30, -1.40, 0.86, 0.31, 0.95, CELL.interior)
    return model(spec, {body = m,
        {name = "column", pivot = {0.39, 0.98, 0.50}, rotation = {-0.35, 0, 0}},
        {name = "steering", parent = "column", mesh = steering_wheel_mesh(0.17)}})
end

-- ---------------------------------------------- the pickup: a heavy diesel, rear-wheel drive, a load bed
SPECS.truck = {
    name = "truck", display = "Haulmark Pickup", kind = "car",
    mass = 3100, inertia = {7600, 8200, 1900}, com = {0, 0.95, 0.45},
    hulls = {{-0.98, 0.55, 0.95, 0.98, 2.36, 2.82}, {-0.98, 0.50, -2.86, 0.98, 1.62, 0.95}},
    seats = {{0.45, 2.02, 1.70, exit = {2.0, 0, 1.70}}, {-0.45, 2.02, 1.70, exit = {-2.0, 0, 1.70}},
             {0.45, 1.98, -1.0, exit = {2.0, 0, -1.0}}, {-0.45, 1.98, -1.0, exit = {-2.0, 0, -1.0}}},
    camera = {first = "full", third = "yaw", distance = 8.5},
    wheel = {radius = 0.42, width = 0.27, rest = 0.30, travel = 0.20, k = 72000, bump = 6500, rebound = 8500,
             mass_w = 45, mu = 0.95, crr = 0.015},
    engine = {idle = 700, redline = 3900, inertia = 0.6, brake = 0.03, stall = 1700,
              curve = {{0, 250}, {700, 380}, {1300, 500}, {1800, 540}, {2600, 520}, {3300, 470}, {3900, 400}, {4400, 260}}},
    gearbox = {ratios = {4.80, 2.85, 1.80, 1.30, 1.00, 0.79}, reverse = 4.40, final = 3.73, efficiency = 0.88, shift = 0.35},
    brakes = {torque = 15000, front = 0.62, handbrake = 6000, abs = true, tc = true},
    steer = {max = 0.58, rate = 1.8, falloff = 18},
    aero = {cda = 2.4, cla = 0.0, y = 1.2},
    float = {volume = 14.0, flood = 0.04},
    health = 160,
}
wheels(SPECS.truck, {
    {name = "wheel_fl", x = 0.84, z = 1.95, steer = true, front = true, load = 1.25},
    {name = "wheel_fr", x = -0.84, z = 1.95, steer = true, front = true, load = 1.25},
    {name = "wheel_rl", x = 0.84, z = -1.50, drive = true, handbrake = true, load = 0.75},
    {name = "wheel_rr", x = -0.84, z = -1.50, drive = true, handbrake = true, load = 0.75},
})

local function truck_model(spec)
    local m = new_mesh()
    local P, D, W = CELL.blue, CELL.door_blue, CELL.win_blue
    -- chassis rails, bumpers
    for _, s in ipairs({1, -1}) do box(m, 0.42 * s, 0.52, -2.80, 0.60 * s, 0.70, 2.70, CELL.metal) end
    box(m, -0.98, 0.50, 2.70, 0.98, 0.78, 2.88, CELL.chrome)
    box(m, -0.98, 0.52, -2.92, 0.98, 0.74, -2.80, CELL.metal)
    -- the cab: nose, front arch, doors, roof with its windows
    hexa(m, box8(-0.98, 0.72, 2.42, 0.98, 1.40, 2.80), {left = P, right = P, top = P, front = CELL.grille, bottom = CELL.trim, back = false})
    hexa(m, box8(-0.98, 0.98, 1.42, 0.98, 1.40, 2.42), {left = P, right = P, top = P, bottom = CELL.trim, front = false, back = false})
    hexa(m, box8(-0.98, 0.62, 0.95, 0.98, 1.40, 1.42), {left = D, right = D, back = P, bottom = CELL.trim, top = false, front = false})
    hexa(m, lofty(1.40, 0.98, -0.98, 0.95, 2.42, 2.36, 0.93, -0.93, 1.00, 2.05), {front = W, left = W, right = W, back = P, top = P, bottom = false})
    side_panel(m, D, 0.985, 2.38, 1.42, 1.0, 1.40)
    side_panel(m, D, -0.985, 2.38, 1.42, 1.0, 1.40)
    front_panel(m, CELL.headlight, 2.805, -0.94, -0.64, 1.02, 1.24)
    front_panel(m, CELL.headlight, 2.805, 0.64, 0.94, 1.02, 1.24)
    front_panel(m, CELL.plate, 2.885, -0.26, 0.26, 0.56, 0.70)
    for _, s in ipairs({1, -1}) do box(m, 0.98 * s, 1.55, 2.20, 1.16 * s, 1.75, 2.30, {all = P, back = CELL.chrome}) end
    -- the bed: floor of planks, walls, tailgate
    box(m, -0.98, 0.90, -2.82, 0.98, 1.02, 0.92, {all = P, top = CELL.planks})
    for _, s in ipairs({1, -1}) do box(m, 0.90 * s, 1.02, -2.82, 0.98 * s, 1.62, 0.92, P) end
    box(m, -0.90, 1.02, 0.84, 0.90, 1.62, 0.92, P)
    box(m, -0.90, 1.02, -2.82, 0.90, 1.58, -2.74, {all = P, top = P})
    back_panel(m, CELL.taillight, -2.825, -0.96, -0.70, 1.10, 1.40)
    back_panel(m, CELL.taillight, -2.825, 0.70, 0.96, 1.10, 1.40)
    back_panel(m, CELL.plate, -2.925, -0.26, 0.26, 0.56, 0.70)
    -- inside the cab
    for _, s in ipairs({1, -1}) do
        box(m, 0.14 * s, 0.98, 1.32, 0.74 * s, 1.08, 1.86, CELL.seat)
        box(m, 0.14 * s, 1.08, 1.20, 0.74 * s, 1.84, 1.32, CELL.seat)
    end
    box(m, -0.96, 1.30, 2.30, 0.96, 1.52, 2.42, {all = CELL.trim, back = CELL.dash})
    box(m, -0.96, 0.96, 1.00, 0.96, 0.98, 2.42, CELL.interior)
    return model(spec, {body = m,
        {name = "column", pivot = {0.45, 1.58, 2.15}, rotation = {-0.55, 0, 0}},
        {name = "steering", parent = "column", mesh = steering_wheel_mesh(0.21)}})
end

-- ---------------------------------------------- the go-kart: a light frame, a single-cylinder engine, a solid axle
SPECS.kart = {
    name = "kart", display = "Pebble Kart", kind = "car",
    mass = 170, inertia = {42, 50, 14}, com = {0, 0.24, -0.08},
    hulls = {{-0.62, 0.05, -0.95, 0.62, 0.44, 1.02}},
    seats = {{0, 1.18, -0.16, exit = {1.3, 0, -0.16}}},
    camera = {first = "full", third = "yaw", distance = 4.5},
    wheel = {radius = 0.135, width = 0.15, rest = 0.06, travel = 0.04, k = 42000, bump = 1300, rebound = 1600,
             mass_w = 3, mu = 1.1, crr = 0.02, rim = CELL.chrome},
    engine = {idle = 2200, redline = 13000, inertia = 0.01, brake = 0.0006, stall = 5200,
              curve = {{0, 3}, {2200, 5}, {5000, 7.5}, {8000, 9.2}, {10000, 9.6}, {12000, 8.6}, {13000, 7.6}, {13600, 5}}},
    gearbox = {ratios = {1.0}, final = 6.3, efficiency = 0.93, shift = 0, clutch = true},
    brakes = {torque = 320, front = 0.0, handbrake = 320, abs = false},
    steer = {max = 0.45, rate = 3.0, falloff = 30},
    diff = "locked",
    aero = {cda = 0.42, cla = 0.0, y = 0.4},
    float = {volume = 0.08, flood = 1.0},
    health = 60,
}
wheels(SPECS.kart, {
    {name = "wheel_fl", x = 0.50, z = 0.55, steer = true, front = true, radius = 0.13, width = 0.13, load = 0.85},
    {name = "wheel_fr", x = -0.50, z = 0.55, steer = true, front = true, radius = 0.13, width = 0.13, load = 0.85},
    {name = "wheel_rl", x = 0.56, z = -0.50, drive = true, handbrake = true, width = 0.19, load = 1.15},
    {name = "wheel_rr", x = -0.56, z = -0.50, drive = true, handbrake = true, width = 0.19, load = 1.15},
})

local function kart_model(spec)
    local m = new_mesh()
    -- the frame: side rails, cross members, axles; a floor pan
    for _, s in ipairs({1, -1}) do box(m, 0.28 * s, 0.07, -0.68, 0.34 * s, 0.11, 0.78, CELL.tube) end
    box(m, -0.34, 0.07, 0.70, 0.34, 0.11, 0.76, CELL.tube)
    box(m, -0.34, 0.07, -0.66, 0.34, 0.11, -0.60, CELL.tube)
    box(m, -0.50, 0.10, 0.53, 0.50, 0.14, 0.57, CELL.metal)
    box(m, -0.62, 0.12, -0.52, 0.62, 0.16, -0.48, CELL.metal)
    box(m, -0.30, 0.05, -0.40, 0.30, 0.07, 0.72, CELL.carbon)
    -- bodywork: nose cone, side pods, the panel over the steering column, a rear bumper
    hexa(m, loftz(0.74, 0.36, -0.36, 0.06, 0.26, 1.02, 0.24, -0.24, 0.06, 0.16), CELL.yellow)
    for _, s in ipairs({1, -1}) do hexa(m, loftz(-0.28, 0.62 * s, 0.36 * s, 0.07, 0.20, 0.36, 0.60 * s, 0.36 * s, 0.07, 0.16), CELL.orange) end
    hexa(m, loftz(0.44, 0.18, -0.18, 0.07, 0.40, 0.62, 0.20, -0.20, 0.07, 0.28), CELL.yellow)
    box(m, -0.60, 0.10, -0.96, 0.60, 0.22, -0.86, CELL.rubber)
    front_panel(m, CELL.plate, 1.021, -0.14, 0.14, 0.08, 0.14)
    -- the seat, the engine beside it with its exhaust
    box(m, -0.21, 0.05, -0.36, 0.21, 0.15, -0.04, CELL.rubber)
    hexa(m, loftz(-0.46, 0.21, -0.21, 0.15, 0.66, -0.36, 0.21, -0.21, 0.15, 0.62), CELL.rubber)
    box(m, -0.48, 0.10, -0.56, -0.24, 0.40, -0.30, {all = CELL.metal, top = CELL.exhaust})
    cylinder(m, "z", -0.36, 0.30, -0.70, 0.04, 0.05, 0.16, 8, CELL.chrome, CELL.exhaust, false)
    return model(spec, {body = m,
        {name = "column", pivot = {0, 0.50, 0.32}, rotation = {-0.55, 0, 0}},
        {name = "steering", parent = "column", mesh = steering_wheel_mesh(0.14)}})
end

-- ---------------------------------------------- the plane: a high-wing two-seat trainer, 75 kW, tricycle gear
SPECS.plane = {
    name = "plane", display = "Skylark Trainer", kind = "plane",
    mass = 760, inertia = {1350, 2000, 1050}, com = {0, 1.30, 0.0},
    hulls = {{-0.56, 0.72, -5.0, 0.56, 2.20, 2.55}, {-4.8, 2.20, -0.85, 4.8, 2.36, 0.60},
             {-1.6, 1.42, -5.35, 1.6, 1.58, -4.30}, {-0.06, 1.58, -5.35, 0.06, 2.85, -3.95}},
    seats = {{0.28, 1.98, 0.35, exit = {1.4, 0, 0.9}}, {-0.28, 1.98, 0.35, exit = {-1.4, 0, 0.9}}},
    camera = {first = "full", third = "full", distance = 11},
    wheel = {radius = 0.26, width = 0.14, rest = 0.30, travel = 0.20, k = 26000, bump = 2600, rebound = 3200,
             mass_w = 6, mu = 0.85, crr = 0.025},
    brakes = {torque = 1800, front = 0.0, abs = false},
    engine = {power = 75000, static_thrust = 2400, eta = 0.80, idle_rpm = 700, max_rpm = 2600, torque = 150},
    steer = {max = 0.35, rate = 1.6, falloff = 12},
    float = {volume = 4.2, flood = 0.006},
    health = 80,
    tracking = 256,
}
wheels(SPECS.plane, {
    {name = "wheel_n", x = 0, z = 1.95, steer = true, front = true, load = 0.5},
    {name = "wheel_l", x = 1.10, z = -0.32, brake = true, load = 1.25},
    {name = "wheel_r", x = -1.10, z = -0.32, brake = true, load = 1.25},
})
-- the lifting surfaces: position (the panel's centre), area, chord and normal directions (with the wing's incidence
-- and dihedral), aspect ratio for the lift slope, the lift at zero angle, the stall angle, and the control that
-- moves its trailing edge (with the share of the angle it gives)
local function surf(t)
    local inc, dih = (t.incidence or 0) * pi / 180, (t.dihedral or 0) * pi / 180
    if t.fin then
        t.cx, t.cy, t.cz = 0, sin(inc), cos(inc)
        t.nx, t.ny, t.nz = 1, 0, 0
    else
        local side = t.x > 0 and 1 or -1
        t.cx, t.cy, t.cz = 0, sin(inc), cos(inc)
        t.nx, t.ny, t.nz = -sin(dih) * side * cos(inc), cos(dih) * cos(inc), -sin(inc)
    end
    t.slope = 2 * pi * t.ar / (t.ar + 2)
    t.wing = t.name:sub(1, 4) == "wing"
    t.stall = (t.stall or 15) * pi / 180
    t.cl0 = t.cl0 or 0
    return t
end
SPECS.plane.surfaces = {
    surf{name = "wing_li", x = 1.45, y = 2.28, z = 0.22, area = 2.6, ar = 6.6, cl0 = 0.28, incidence = 2, dihedral = 1.5, cd0 = 0.008},
    surf{name = "wing_ri", x = -1.45, y = 2.28, z = 0.22, area = 2.6, ar = 6.6, cl0 = 0.28, incidence = 2, dihedral = 1.5, cd0 = 0.008},
    surf{name = "wing_lo", x = 3.60, y = 2.31, z = 0.22, area = 3.5, ar = 6.6, cl0 = 0.28, incidence = 1.5, dihedral = 1.5, cd0 = 0.008,
         control = "roll", sign = -1, tau = 0.42, stall = 16},
    surf{name = "wing_ro", x = -3.60, y = 2.31, z = 0.22, area = 3.5, ar = 6.6, cl0 = 0.28, incidence = 1.5, dihedral = 1.5, cd0 = 0.008,
         control = "roll", sign = 1, tau = 0.42, stall = 16},
    surf{name = "tail_l", x = 0.85, y = 1.50, z = -4.62, area = 1.65, ar = 3.0, incidence = -1.5, cd0 = 0.01,
         control = "pitch", sign = -1, tau = 0.55, stall = 18},
    surf{name = "tail_r", x = -0.85, y = 1.50, z = -4.62, area = 1.65, ar = 3.0, incidence = -1.5, cd0 = 0.01,
         control = "pitch", sign = -1, tau = 0.55, stall = 18},
    surf{name = "fin", fin = true, x = 0, y = 2.15, z = -4.65, area = 1.35, ar = 2.6, cd0 = 0.01,
         control = "yaw", sign = -1, tau = 0.5, stall = 20},
}
SPECS.plane.max_deflection = {pitch = 25 * pi / 180, roll = 18 * pi / 180, yaw = 25 * pi / 180}
SPECS.plane.drag_points = {{0, 1.45, 0.4, 0.38}, {0, 0.55, -0.1, 0.12}}   -- x, y, z, CdA: the fuselage, the gear

local function plane_model(spec)
    local m = new_mesh()
    local Wh, R, Wi = CELL.white, CELL.red, CELL.win_white
    -- the fuselage: cowling, cabin, tail cone
    hexa(m, loftz(1.55, 0.50, -0.50, 0.90, 1.95, 2.50, 0.38, -0.38, 1.12, 1.80), {all = Wh, back = false})
    hexa(m, box8(-0.56, 0.72, -0.95, 0.56, 1.30, 1.55), {all = Wh, top = false})
    hexa(m, lofty(1.30, 0.56, -0.56, -0.95, 1.55, 2.20, 0.54, -0.54, -0.85, 0.60), {left = Wi, right = Wi, front = Wi, back = Wh, top = Wh, bottom = false})
    hexa(m, loftz(-5.00, 0.12, -0.12, 1.36, 1.66, -0.95, 0.56, -0.56, 0.72, 2.20), {all = Wh, front = false})
    side_panel(m, R, 0.565, 1.55, -0.95, 1.10, 1.22)
    side_panel(m, R, -0.565, 1.55, -0.95, 1.10, 1.22)
    m:quad({0.495, 1.22, -1.6}, {0.322, 1.22, -3.2}, {0.322, 1.70, -3.2}, {0.495, 1.70, -1.6}, CELL.reg)
    m:quad({-0.322, 1.22, -3.2}, {-0.495, 1.22, -1.6}, {-0.495, 1.70, -1.6}, {-0.322, 1.70, -3.2}, CELL.reg)
    cylinder(m, "z", 0, 1.48, 2.62, 0.20, 0.03, 0.12, 12, CELL.chrome, false, CELL.chrome)
    cylinder(m, "z", -0.30, 0.86, 2.10, 0.05, 0.05, 0.25, 6, CELL.exhaust, CELL.exhaust, false)
    -- wings (the inner panels: the outer ones end in the ailerons), struts, the tail's fixed parts
    for _, s in ipairs({1, -1}) do
        hexa(m, box8(0.54 * s, 2.20, -0.85, 2.40 * s, 2.36, 0.60), {all = Wh, front = Wh})
        hexa(m, box8(2.40 * s, 2.21, -0.55, 4.75 * s, 2.35, 0.58), Wh)
        box(m, 4.75 * s, 2.21, -0.85, 4.82 * s, 2.35, 0.58, R)
        hexa(m, {[1 + (s > 0 and 0 or 1)] = {0.50 * s, 0.86, 0.10}, [1 + (s > 0 and 1 or 0)] = {0.56 * s, 0.86, 0.10},
                 [3 + (s > 0 and 0 or 1)] = {2.55 * s, 2.20, 0.10}, [3 + (s > 0 and 1 or 0)] = {2.61 * s, 2.20, 0.10},
                 [5 + (s > 0 and 0 or 1)] = {0.50 * s, 0.86, 0.18}, [5 + (s > 0 and 1 or 0)] = {0.56 * s, 0.86, 0.18},
                 [7 + (s > 0 and 0 or 1)] = {2.55 * s, 2.20, 0.18}, [7 + (s > 0 and 1 or 0)] = {2.61 * s, 2.20, 0.18}}, CELL.alu)
        box(m, 0.10 * s, 1.44, -5.00, 1.60 * s, 1.56, -4.35, Wh)
        box(m, 1.60 * s, 1.44, -5.00, 1.66 * s, 1.56, -4.35, R)
    end
    hexa(m, loftz(-5.0, 0.05, -0.05, 1.56, 2.85, -3.90, 0.05, -0.05, 1.56, 1.70), {all = Wh, left = Wh, right = Wh})
    -- landing gear: the nose leg, the main legs
    box(m, -0.04, 0.26, 1.91, 0.04, 0.95, 1.99, CELL.metal)
    for _, s in ipairs({1, -1}) do
        hexa(m, loftz(-0.50, 1.10 * s + 0.03, 1.10 * s - 0.03, 0.26, 0.32, -0.40, 0.36 * s + 0.03, 0.36 * s - 0.03, 0.76, 0.80), CELL.metal)
    end
    -- inside: two seats, the panel
    for _, s in ipairs({1, -1}) do
        box(m, 0.06 * s, 0.86, 0.05, 0.50 * s, 0.98, 0.55, CELL.seat)
        box(m, 0.06 * s, 0.98, -0.05, 0.50 * s, 1.62, 0.05, CELL.seat)
    end
    box(m, -0.54, 1.30, 1.20, 0.54, 1.52, 1.40, {all = CELL.trim, back = CELL.dash})
    box(m, -0.54, 0.80, -0.95, 0.54, 0.82, 1.55, CELL.interior)
    -- the moving parts: ailerons, elevator, rudder, the propeller and its disc
    local blades = new_mesh()
    box(blades, -0.05, 0.10, -0.03, 0.05, 0.92, 0.03, CELL.wood)
    box(blades, -0.05, -0.92, -0.03, 0.05, -0.10, 0.03, CELL.wood)
    box(blades, -0.051, 0.80, -0.031, 0.051, 0.92, 0.031, CELL.prop_tip)
    box(blades, -0.051, -0.92, -0.031, 0.051, -0.80, 0.031, CELL.prop_tip)
    local disc = new_mesh()
    cylinder(disc, "z", 0, 0, 0, 0.93, 0.93, 0.005, 24, false, CELL.disc, CELL.disc)
    local fin_rudder = new_mesh()
    hexa(fin_rudder, loftz(-0.36, 0.045, -0.045, -0.08, 1.30, 0, 0.05, -0.05, -0.08, 1.30), {all = Wh, left = R, right = R, back = R})
    return model(spec, {body = m,
        {name = "aileron_l", pivot = {3.58, 2.28, -0.55}, mesh = (function()
            local a = new_mesh(); box(a, -1.18, -0.06, -0.30, 1.17, 0.06, 0, Wh); return a end)()},
        {name = "aileron_r", pivot = {-3.58, 2.28, -0.55}, mesh = (function()
            local a = new_mesh(); box(a, -1.17, -0.06, -0.30, 1.18, 0.06, 0, Wh); return a end)()},
        {name = "elevator", pivot = {0, 1.50, -5.00}, mesh = (function()
            local a = new_mesh(); box(a, -1.62, -0.05, -0.34, 1.62, 0.05, 0, Wh); box(a, -1.66, -0.05, -0.34, -1.62, 0.05, 0, R); box(a, 1.62, -0.05, -0.34, 1.66, 0.05, 0, R); return a end)()},
        {name = "rudder", pivot = {0, 1.56, -5.00}, mesh = fin_rudder},
        {name = "prop", pivot = {0, 1.48, 2.72}, mesh = blades},
        {name = "prop_disc", pivot = {0, 1.48, 2.76}, mesh = disc}})
end

-- ---------------------------------------------------------------- the physics

-- a Pacejka "magic formula" curve: B stiffness, C shape, D peak, E curvature
local function magic(x, B, C, D, E)
    local bx = B * x
    return D * sin(C * atan(bx - E * (bx - atan(bx))))
end
local TYRE = {bx = 11.0, cx = 1.45, ex = 0.20, by = 9.5, cy = 1.35, ey = -0.6}

-- the grip of the block a tyre stands on, from its slipperiness: most blocks 0.6 (full grip), slime 0.8, ice 0.98
local function grip(slip)
    if slip <= 0.61 then return 1.0 end
    return max(0.06, (1 - slip) / 0.4)
end

-- the engine's torque at rpm, from its curve
local function torque_at(curve, rpm)
    if rpm <= curve[1][1] then return curve[1][2] end
    for i = 2, #curve do
        local a, b = curve[i - 1], curve[i]
        if rpm <= b[1] then return a[2] + (b[2] - a[2]) * (rpm - a[1]) / (b[1] - a[1]) end
    end
    return curve[#curve][2]
end

-- One wheel for one sub-step: the suspension's ray, its force, the tyre's forces at the contact, the wheel's spin.
-- ws is the wheel's state, wd its spec; drive and brake are torques at the wheel, steer its angle (left positive).
local function wheel_step(rb, ws, wd, dt, drive, brake, steer, abs_on, tc_on)
    local ux, uy, uz = rb:dir(0, 1, 0)
    local ax, ay, az = rb:point(wd.x, wd.anchor, wd.z)
    local len = wd.rest + wd.radius
    local I, R = wd.inertia, wd.radius
    local t, nx, ny, nz, slip = rb:raycast(ax, ay, az, -ux, -uy, -uz, len)
    if not t then
        local om = ws.omega + drive * dt / I
        local tb = brake * dt / I
        if abs(om) <= tb then om = 0 else om = om - sign(om) * tb end
        ws.omega = om * (1 - 0.3 * dt)
        ws.comp, ws.contact, ws.fz = 0, false, 0
        return
    end
    local comp = len - t
    local vcomp = (comp - ws.comp) / dt
    ws.comp, ws.contact = comp, true
    local fs = wd.k * comp + (vcomp > 0 and wd.bump or wd.rebound) * vcomp
    if comp > wd.travel then fs = fs + wd.k * 10 * (comp - wd.travel) + wd.bump * 2 * max(vcomp, 0) end
    if fs < 0 then fs = 0 end
    local px, py, pz = ax - ux * t, ay - uy * t, az - uz * t
    -- the wheel's heading on the ground plane, and its side (left)
    local hx, hy, hz = rb:dir(sin(steer), 0, cos(steer))
    local d = hx * nx + hy * ny + hz * nz
    local fx, fy, fz = hx - nx * d, hy - ny * d, hz - nz * d
    local fl = sqrt(fx * fx + fy * fy + fz * fz)
    if fl < 1e-6 then fx, fy, fz, fl = hx, hy, hz, 1 end
    fx, fy, fz = fx / fl, fy / fl, fz / fl
    local sx, sy, sz = ny * fz - nz * fy, nz * fx - nx * fz, nx * fy - ny * fx
    local vx, vy, vz = rb:velocity_at(px, py, pz)
    local vlong, vlat = vx * fx + vy * fy + vz * fz, vx * sx + vy * sy + vz * sz
    local Fz = fs * max(0, ux * nx + uy * ny + uz * nz)
    local mu = wd.mu * grip(slip)
    ws.fz, ws.mu = Fz, mu
    -- the drive (with traction control: eased off while the wheel spins up), the brake (with ABS: eased off while the
    -- wheel locks), then the tyre
    local veps = max(abs(vlong), 1.5)
    local kappa0 = (ws.omega * R - vlong) / veps
    if tc_on and drive * kappa0 > 0 and abs(kappa0) > 0.10 then drive = drive * 0.3 end
    local om = ws.omega + drive * dt / I
    if abs_on and brake > 0 and kappa0 * sign(vlong) < -0.12 and abs(vlong) > 2 then brake = brake * 0.35 end
    local tb = brake * dt / I
    if abs(om) <= tb then om = 0 else om = om - sign(om) * tb end
    local kappa = (om * R - vlong) / veps
    local alpha = atan2(vlat, veps)
    local Fx = mu * Fz * magic(kappa, TYRE.bx, TYRE.cx, 1, TYRE.ex)
    local Fy = -mu * Fz * magic(alpha, TYRE.by, TYRE.cy, 1, TYRE.ey)
    -- the friction ellipse
    local lim = mu * Fz
    if lim > 0 then
        local r = (Fx * Fx + Fy * Fy) / (lim * lim)
        if r > 1 then local s = 1 / sqrt(r); Fx, Fy = Fx * s, Fy * s end
    end
    -- the spin with the tyre's torque, never through zero slip in one step
    local om2 = om - Fx * R * dt / I
    if (om2 * R - vlong) * (om * R - vlong) < 0 then
        om2 = vlong / R
        Fx = (om - om2) * I / (R * dt)
    end
    ws.omega = om2
    ws.slip = abs(kappa) + abs(alpha)
    local frr = -wd.crr * Fz * clamp(vlong / 0.5, -1, 1)
    local Fl = Fx + frr
    rb:force(ux * fs + fx * Fl + sx * Fy, uy * fs + fy * Fl + sy * Fy, uz * fs + fz * Fl + sz * Fy, px, py, pz)
end

-- the wheels' steering angles for the virtual angle delta: Ackermann, the inner wheel more
local function ackermann(spec, delta)
    local fl, rl
    for _, w in ipairs(spec.wheels) do
        if w.steer then fl = fl or w end
        if not w.steer and w.x > 0 then rl = rl or w end
    end
    if not spec.wheelbase then
        local zf, zr, track = 0, 0, 0
        for _, w in ipairs(spec.wheels) do
            if w.steer then zf = w.z; track = max(track, abs(w.x) * 2) else zr = w.z end
        end
        spec.wheelbase, spec.track = abs(zf - zr), track
    end
    return function(w)
        if not w.steer then return 0 end
        if abs(delta) < 1e-4 or spec.track == 0 then return delta end
        local L, T = spec.wheelbase, spec.track
        local Rt = L / math.tan(abs(delta))
        local inner = (delta > 0) == (w.x > 0)
        local a = atan(L / (Rt + (inner and -T / 2 or T / 2)))
        return a * sign(delta)
    end
end

-- the controls this tick: the driver's (vanilla's steering input and the mod's keys) or a script's autopilot
local function controls(body, st)
    local inp = body.input or {}
    local a = st.auto
    if a then
        a.ticks = a.ticks - 1
        if a.ticks <= 0 then st.auto = nil end
        return a
    end
    local c = {forward = inp.forward or 0, strafe = inp.strafe or 0, jump = inp.jump, up = inp.up, down = inp.down,
               yaw_left = inp.yaw_left, yaw_right = inp.yaw_right, gearbox = inp.gearbox}
    return c
end

-- ---------------------------------------------- the cars' driveline

local function car_drive(spec, st, c, dt)
    local e, gb = spec.engine, spec.gearbox
    local rb = st.rb
    local fx, fy, fz = rb:dir(0, 0, 1)
    local vf = rb.vx * fx + rb.vy * fy + rb.vz * fz
    local throttle_in, brake_in
    if c.throttle then
        throttle_in, brake_in = c.throttle, c.brake or 0
        if c.reverse and st.gear >= 0 then st.gear = -1 end
    else
        local f = c.forward or 0
        throttle_in, brake_in = f > 0.1 and 1 or 0, f < -0.1 and 1 or 0
        -- reverse: hold the brake when stopped; back to drive the same way with the throttle
        if st.gear > 0 and brake_in > 0 and vf < 0.4 then
            st.rev_hold = st.rev_hold + dt
            if st.rev_hold > 0.35 then st.gear = -1; st.rev_hold = 0 end
        elseif st.gear < 0 and throttle_in > 0 and vf > -0.4 then
            st.rev_hold = st.rev_hold + dt
            if st.rev_hold > 0.35 then st.gear = 1; st.rev_hold = 0 end
        else
            st.rev_hold = 0
        end
        if st.gear < 0 then throttle_in, brake_in = brake_in, throttle_in end
    end
    if st.health <= 0 or st.flooded then throttle_in = 0 end
    st.throttle = approach(st.throttle, throttle_in, dt * 5)
    st.brake = approach(st.brake, brake_in, dt * 8)
    -- the gearbox: manual R / V, or automatic
    local up, down = c.up and not st.prev_up, c.down and not st.prev_down
    st.prev_up, st.prev_down = c.up, c.down
    if c.gearbox and not st.prev_mode then st.manual = not st.manual end
    st.prev_mode = c.gearbox
    local n = #gb.ratios
    -- the driven wheels' speed, and the engine's from it
    local wsum, nd = 0, 0
    for i, w in ipairs(spec.wheels) do if w.drive then wsum = wsum + st.wheels[i].omega; nd = nd + 1 end end
    local wom = nd > 0 and wsum / nd or 0
    local ratio = st.gear > 0 and gb.ratios[st.gear] or (st.gear < 0 and -(gb.reverse or gb.ratios[1]) or 0)
    local total = ratio * gb.final
    local rpm_w = abs(wom * total) * 60 / (2 * pi)
    if st.shift_t > 0 then st.shift_t = st.shift_t - dt end
    if n > 1 and st.gear > 0 and st.shift_t <= 0 then
        if st.manual then
            if up and st.gear < n then st.gear, st.shift_t = st.gear + 1, gb.shift end
            if down and st.gear > 1 then st.gear, st.shift_t = st.gear - 1, gb.shift end
        else
            local up_rpm = e.redline * (0.62 + 0.32 * st.throttle)
            local down_rpm = e.redline * (0.28 + 0.12 * st.throttle)
            if rpm_w > up_rpm and st.gear < n then st.gear, st.shift_t = st.gear + 1, gb.shift
            elseif rpm_w < down_rpm and st.gear > 1 then st.gear, st.shift_t = st.gear - 1, gb.shift * 0.6 end
        end
    end
    -- the engine: a torque converter (or a centrifugal clutch) lets it run above the wheels' speed when pulling away
    local stall = e.idle + (e.stall - e.idle) * st.throttle
    local rpm, mult = rpm_w, 1
    if rpm_w < stall then
        rpm = stall
        if not gb.clutch then mult = 1 + 0.9 * (1 - rpm_w / stall) end
    end
    if gb.clutch and rpm_w < e.idle * 1.6 and st.throttle < 0.05 then mult = 0 end   -- the clutch is out
    rpm = min(rpm, e.redline * 1.08)
    st.rpm = st.rpm + (rpm - st.rpm) * min(1, dt * 12)
    local te = torque_at(e.curve, rpm) * st.throttle
    if rpm >= e.redline then te = 0 end                                            -- the limiter
    if st.throttle < 0.05 and rpm_w > e.idle then te = te - e.brake * rpm_w end   -- engine braking
    if st.shift_t > 0 or st.gear == 0 then te = 0 end
    local drive = te * mult * total * gb.efficiency
    -- the brakes: front and rear shares; the handbrake on the rear
    local bt, hb = spec.brakes.torque * st.brake, (c.jump or st.parked) and spec.brakes.handbrake or 0
    return drive / max(nd, 1), bt, hb
end

-- ---------------------------------------------- the plane's aerodynamics

-- the lift and drag coefficients of a surface at angle alpha: the linear range, then the stall's break towards a
-- flat plate's (which is also what a wing is at any angle far past the stall, backwards included)
local function coefficients(s, alpha)
    local lin = s.cl0 + s.slope * alpha
    local cd_i = lin * lin / (pi * 0.8 * s.ar)
    local flat_l = 1.1 * sin(2 * alpha)
    local sa = sin(alpha)
    local flat_d = 1.25 * sa * sa + s.cd0
    local over = 0
    local stall_hi, stall_lo = s.stall, -s.stall * 0.9
    if alpha > stall_hi then over = (alpha - stall_hi) / 0.12 elseif alpha < stall_lo then over = (stall_lo - alpha) / 0.12 end
    if over <= 0 then return lin, s.cd0 + cd_i end
    local t = min(1, over)
    t = t * t * (3 - 2 * t)
    -- the lift falls away past the stall faster than the flat plate's rises
    local cl = lin * (1 - t) + flat_l * t * 0.8
    local cd = (s.cd0 + cd_i) * (1 - t) + flat_d * t
    return cl, cd
end

local function plane_forces(spec, st, rb, dt)
    local defl = st.defl
    local aoa_sum, aoa_w, stalled = 0, 0, false
    for _, s in ipairs(spec.surfaces) do
        local px, py, pz = rb:point(s.x, s.y, s.z)
        local vx, vy, vz = rb:velocity_at(px, py, pz)
        local lx, ly, lz = rb:local_dir(vx, vy, vz)
        local u = lx * s.cx + ly * s.cy + lz * s.cz
        local w = lx * s.nx + ly * s.ny + lz * s.nz
        local q2 = u * u + w * w
        if q2 > 0.01 then
            local sp = sqrt(q2)
            local alpha = atan2(-w, u)
            local da = s.control and defl[s.control] * s.sign * s.tau or 0
            local cl, cd = coefficients(s, alpha + da)
            if s.wing then
                if alpha > s.stall or alpha < -s.stall * 0.9 then stalled = true end
                aoa_sum, aoa_w = aoa_sum + alpha * s.area, aoa_w + s.area
            end
            local q = 0.5 * RHO * q2 * s.area
            -- drag against the airflow in the surface's plane, lift square to it
            local du, dw = -u / sp, -w / sp
            local lu, lw = -w / sp, u / sp
            local fu, fw = q * (cl * lu + cd * du), q * (cl * lw + cd * dw)
            local fx, fy, fz = s.cx * fu + s.nx * fw, s.cy * fu + s.ny * fw, s.cz * fu + s.nz * fw
            local wx, wy, wz = rb:dir(fx, fy, fz)
            rb:force(wx, wy, wz, px, py, pz)
        end
    end
    st.aoa = aoa_w > 0 and aoa_sum / aoa_w or 0
    st.stalled = stalled
    -- the fuselage's and the gear's drag
    for _, d in ipairs(spec.drag_points) do
        local px, py, pz = rb:point(d[1], d[2], d[3])
        local vx, vy, vz = rb:velocity_at(px, py, pz)
        local v = sqrt(vx * vx + vy * vy + vz * vz)
        local k = -0.5 * RHO * d[4] * v
        rb:force(vx * k, vy * k, vz * k, px, py, pz)
    end
    -- the propeller: the static thrust, or the engine's power at the airspeed, whichever is less; its torque rolls
    -- the plane the other way
    local e = spec.engine
    local fx, fy, fz = rb:dir(0, 0, 1)
    local vf = max(rb.vx * fx + rb.vy * fy + rb.vz * fz, 0)
    local thr = (st.health > 0 and not st.flooded) and st.throttle or 0
    local thrust = thr * min(e.static_thrust, e.eta * e.power / max(vf, 1))
    local px, py, pz = rb:point(0, 1.48, 2.70)
    rb:force(fx * thrust, fy * thrust, fz * thrust, px, py, pz)
    local tx, ty, tz = rb:dir(0, 0, -e.torque * thr)
    rb:torque(tx, ty, tz)
    st.rpm = st.rpm + ((e.idle_rpm + (e.max_rpm - e.idle_rpm) * (0.55 * thr + 0.45 * min(1, vf / 50) * thr + 0.1 * min(1, vf / 50))) * (st.health > 0 and 1 or 0) - st.rpm) * min(1, dt * 4)
end

-- ---------------------------------------------------------------- the server's tick

local function sync_out(body, spec, st)
    local s = body.sync
    local rb = st.rb
    local fx, fy, fz = rb:dir(0, 0, 1)
    local speed = rb.vx * fx + rb.vy * fy + rb.vz * fz
    s[1], s[2], s[3], s[4] = speed, st.rpm, st.gear or 0, st.steer
    s[5], s[6], s[7] = st.throttle, st.brake, st.health
    local k = 8
    if spec.kind == "plane" then
        s[8], s[9], s[10] = st.defl.pitch, st.defl.roll, st.defl.yaw
        s[11], s[12], s[13] = st.aoa, rb.vy, st.agl or 0
        local v = sqrt(rb.vx * rb.vx + rb.vy * rb.vy + rb.vz * rb.vz)
        s[14], s[15] = v, st.stalled and 1 or 0
        k = 16
    else
        s[8] = st.manual and 1 or 0
        k = 9
    end
    for i, w in ipairs(spec.wheels) do
        local ws = st.wheels[i]
        s[k], s[k + 1], s[k + 2] = ws.contact and ws.comp or 0, ws.omega, ws.steer
        k = k + 3
    end
    s[k] = st.flooded and 1 or (st.wet and 0.5 or 0)
    for i = k + 1, #s do s[i] = nil end
end

local function new_state(body, spec)
    local rb = PH.body{mass = spec.mass, inertia = spec.inertia, com = spec.com, hulls = spec.hulls, friction = 0.45,
                       restitution = 0.12, dimension = body.dimension, angular_damping = 0.05}
    rb:from(body)
    local d = body.data
    local st = {rb = rb, wheels = {}, gear = d.gear or 1, manual = d.manual == 1, throttle = d.throttle or 0, brake = 0,
                steer = 0, rpm = 0, shift_t = 0, rev_hold = 0, health = d.health or spec.health, sleep = 0, seal = d.seal or 1,
                defl = {pitch = 0, roll = 0, yaw = 0}, aoa = 0, bodies = {}}
    for i = 1, #spec.wheels do st.wheels[i] = {omega = 0, comp = 0, steer = 0, contact = false, fz = 0, mu = 1, slip = 0} end
    if spec.kind == "plane" and st.gear == 1 then st.gear = 0 end
    body.st = st
    return st
end

local function save_state(body, st)
    local d = body.data
    d.gear, d.manual, d.health, d.seal = st.gear, st.manual and 1 or 0, st.health, st.seal
    d.throttle = st.throttle
end

local function damage(body, st, spec, amount)
    if amount <= 0 then return end
    local was = st.health
    st.health = max(0, st.health - amount)
    if was > 0 and st.health <= 0 then
        sc.world.play_sound("minecraft:entity.generic.explode", body.x, body.y + 1, body.z, 0.6, 1.3, body.dimension)
    elseif amount > 4 then
        sc.world.play_sound("minecraft:entity.zombie.attack_iron_door", body.x, body.y + 1, body.z, min(1, amount / 20), 0.7, body.dimension)
    end
end

-- a hit entity: hurt by the closing speed past 4 m/s (a walk is not a hit)
local function hit_entity(body, st)
    return function(id, kind, speed)
        if speed > 4 then
            pcall(sc.entities.damage, id, (speed - 4) * 1.6, body.dimension)
            damage(body, st, nil, (speed - 4) * 0.3)
        end
    end
end

local NEAR = {}
local function vehicle_tick(body, spec)
    local st = body.st or new_state(body, spec)
    local rb = st.rb
    -- moved by something else (a command, a chunk reload): start from there
    if st.lx and (abs(body.x - st.lx) + abs(body.y - st.ly) + abs(body.z - st.lz) > 1e-3) then rb:from(body) end
    local c = controls(body, st)
    local driven = body.driver ~= nil or st.auto ~= nil
    st.parked = not driven
    -- asleep: a parked vehicle at rest is left alone, looked at again every second
    if st.sleep > 40 and not driven and body.age % 20 ~= 0 then
        rb:to(body)
        st.lx, st.ly, st.lz = body.x, body.y, body.z
        return
    end
    -- the controls into steering, throttle, brakes, surfaces
    local fx, fy, fz = rb:dir(0, 0, 1)
    local vf = rb.vx * fx + rb.vy * fy + rb.vz * fz
    local speed = sqrt(rb.vx * rb.vx + rb.vy * rb.vy + rb.vz * rb.vz)
    local sp = spec.steer
    local drive, brake, handbrake = 0, 0, 0
    if spec.kind == "plane" then
        local yaw_in = c.yaw or ((c.yaw_left and 1 or 0) - (c.yaw_right and 1 or 0))
        local pitch_in = c.pitch or -(c.forward or 0)
        local roll_in = c.roll or (c.strafe or 0)
        if c.throttle then st.throttle = clamp(c.throttle, 0, 1)
        else st.throttle = clamp(st.throttle + ((c.up and 1 or 0) - (c.down and 1 or 0)) * 0.6 * DT, 0, 1) end
        local md = spec.max_deflection
        st.defl.pitch = approach(st.defl.pitch, clamp(pitch_in, -1, 1) * md.pitch, DT * 2.5)
        st.defl.roll = approach(st.defl.roll, clamp(roll_in, -1, 1) * md.roll, DT * 2.5)
        st.defl.yaw = approach(st.defl.yaw, clamp(yaw_in, -1, 1) * md.yaw, DT * 2.5)
        st.steer = approach(st.steer, clamp(yaw_in, -1, 1) * sp.max / (1 + abs(vf) / sp.falloff), DT * sp.rate)
        brake = (c.jump or c.brake and c.brake > 0 or st.parked) and spec.brakes.torque or 0
        st.brake = brake > 0 and 1 or 0
    else
        local steer_in = c.steer or c.strafe or 0
        st.steer = approach(st.steer, clamp(steer_in, -1, 1) * sp.max / (1 + abs(vf) / sp.falloff), DT * sp.rate)
        drive, brake, handbrake = car_drive(spec, st, c, DT)
    end
    local steer_of = ackermann(spec, st.steer)
    -- the world round the vehicle for this tick, and the other vehicles near
    local n = 8
    local step = speed * DT / n
    if step > 0.25 then n = min(24, math.ceil(speed * DT / 0.25)) end
    local dt = DT / n
    rb.dim = body.dimension
    rb:gather(DT, 0.6, 0.8)
    local nb = rb:nearby_bodies(body.id, NEAR, body.dimension)
    local others = st.bodies
    for i = #others, 1, -1 do others[i] = nil end
    for i = 1, nb do
        local ob = sc.bodies.get(NEAR[i])
        if ob and ob.st then others[#others + 1] = ob.st; ob.st.sleep = 0 end
    end
    -- buoyancy: points over the hull's lower part, flooding as it sits in water
    local fl = spec.float
    if not st.float_points then
        local h = {math.huge, math.huge, math.huge, -math.huge, -math.huge, -math.huge}
        for _, b in ipairs(spec.hulls) do
            for k = 1, 3 do h[k] = min(h[k], b[k]); h[k + 3] = max(h[k + 3], b[k + 3]) end
        end
        if spec.kind == "plane" then h = spec.hulls[1] end
        local pts, per = {}, fl.volume / 8
        for _, x in ipairs({h[1] * 0.6, h[4] * 0.6}) do for _, z in ipairs({h[3] * 0.7, h[6] * 0.7}) do
            for _, y in ipairs({h[2] + 0.1, h[2] + min(1.0, (h[5] - h[2]) / 2)}) do pts[#pts + 1] = {x, y, z, per} end
        end end
        st.float_points, st.float_scaled = pts, {}
        for i, p in ipairs(pts) do st.float_scaled[i] = {p[1], p[2], p[3], p[4]} end
    end
    local worst = 0
    local fz_total = 0
    for _ = 1, n do
        -- wheels
        for i, wd in ipairs(spec.wheels) do
            local ws = st.wheels[i]
            local sa = steer_of(wd)
            ws.steer = sa
            local bt = 0
            if spec.kind == "plane" then bt = (wd.brake and brake or 0) * 0.5
            else
                bt = brake * (wd.front and spec.brakes.front or (1 - spec.brakes.front)) * 0.5
                if wd.handbrake then bt = bt + handbrake * 0.5 end
            end
            wheel_step(rb, ws, wd, dt, wd.drive and drive or 0, bt, sa, spec.brakes.abs, spec.brakes.tc)
        end
        -- a solid axle turns both its wheels as one
        if spec.diff == "locked" then
            local a, b
            for i, wd in ipairs(spec.wheels) do if wd.drive then if a then b = i else a = i end end end
            if a and b then local m = (st.wheels[a].omega + st.wheels[b].omega) / 2; st.wheels[a].omega, st.wheels[b].omega = m, m end
        end
        -- air
        if spec.kind == "plane" then plane_forces(spec, st, rb, dt)
        else
            local a = spec.aero
            local v = sqrt(rb.vx * rb.vx + rb.vy * rb.vy + rb.vz * rb.vz)
            local px, py, pz = rb:point(0, a.y, 0)
            local k = -0.5 * RHO * a.cda * v
            local ux, uy, uz = rb:dir(0, 1, 0)
            local down = -0.5 * RHO * a.cla * v * v
            rb:force(rb.vx * k + ux * down, rb.vy * k + uy * down, rb.vz * k + uz * down, px, py, pz)
        end
        -- water
        if rb.nl > 0 then
            for i, p in ipairs(st.float_points) do st.float_scaled[i][4] = p[4] * st.seal end
            local sub = rb:buoyancy(st.float_scaled, 900 * spec.mass / 1000)
            st.wet = sub > 0
            if sub > 0 then st.seal = max(0.12, st.seal - fl.flood * dt * (sub / max(fl.volume * st.seal, 0.01))) end
        end
        rb:integrate(dt)
        local nc, impact = rb:collide(6)
        if impact > worst then worst = impact end
        for _, o in ipairs(others) do
            local nc2, imp2 = rb:collide_body(o.rb, 4)
            if imp2 > worst then worst = imp2 end
            if nc2 > 0 and imp2 > 3 then damage(body, o, nil, (imp2 - 3) * 2.5) end
        end
    end
    -- what the vehicle hit this tick
    if worst > 6 then damage(body, st, spec, (worst - 6) * 3.5) end
    rb:collide_entities(body.id, hit_entity(body, st), function(kind) return kind == "player" and 80 or 60 end, body.dimension)
    -- lava burns it
    local _, kind = rb:liquid_at(rb.x, rb.y, rb.z)
    if kind == 2 then damage(body, st, spec, 2) end
    -- the engine floods when its intake is under water
    local ex, ey, ez = rb:point(0, spec.com[2] + 0.2, spec.hulls[1][6] * 0.6)
    st.flooded = rb:liquid_at(ex, ey, ez) > 0
    -- height over the ground under the plane
    if spec.kind == "plane" then
        local t = rb:raycast(rb.x, rb.y, rb.z, 0, -1, 0, 1.4)
        st.agl = t and max(0, t - spec.com[2]) or nil
        if not st.agl then st.agl = max(0, rb.y - spec.com[2] - sc.world.height(floor(rb.x), floor(rb.z), body.dimension)) end
    end
    -- to sleep when parked and still on its wheels
    local all_down = true
    for i = 1, #spec.wheels do if not st.wheels[i].contact then all_down = false end end
    local spin = abs(rb.wx) + abs(rb.wy) + abs(rb.wz)
    if not driven and speed < 0.06 and spin < 0.06 and all_down and not st.wet then
        st.sleep = st.sleep + 1
        if st.sleep > 40 then rb.vx, rb.vy, rb.vz, rb.wx, rb.wy, rb.wz = 0, 0, 0, 0, 0, 0 end
    else st.sleep = 0 end
    rb:to(body)
    st.lx, st.ly, st.lz = body.x, body.y, body.z
    sync_out(body, spec, st)
    save_state(body, st)
end

-- ---------------------------------------------------------------- the client: wheels, surfaces, propeller

local function animate(spec)
    local plane = spec.kind == "plane"
    return function(pose, body)
        local s = body.sync
        if not s or #s == 0 then return end
        local a = body.anim
        if not a then a = {spin = {}, prop = 0}; body.anim = a end
        local k = plane and 16 or 9
        for i, w in ipairs(spec.wheels) do
            local comp, omega, steer = s[k] or 0, s[k + 1] or 0, s[k + 2] or 0
            k = k + 3
            a.spin[i] = ((a.spin[i] or 0) + omega * DT) % (2 * pi * 64)
            local p = pose[w.name]
            if p then
                -- the wheel hangs at full droop in the air, rises with the compression on the ground
                p.y = w.anchor - w.rest + comp
                p.rx = a.spin[i]
                p.ry = steer
            end
        end
        if pose.steering then pose.steering.rz = -(s[4] or 0) * 5 end
        if plane then
            local rpm = s[2] or 0
            -- the blades seen turning as fast as a camera at 20 frames a second would show them, the disc at speed
            a.prop = (a.prop + min(rpm, 380) / 60 * 2 * pi * DT) % (2 * pi * 64)
            pose.prop.rz = a.prop
            pose.prop.visible = rpm < 1200
            pose.prop_disc.visible = rpm >= 900
            local pitch, roll, yaw = s[8] or 0, s[9] or 0, s[10] or 0
            pose.elevator.rx = pitch
            pose.aileron_l.rx = roll
            pose.aileron_r.rx = -roll
            pose.rudder.ry = -yaw
        end
    end
end

-- ---------------------------------------------------------------- registration

local MODELS = {car = car_model, truck = truck_model, kart = kart_model, plane = plane_model}
for _, kind in ipairs({"car", "truck", "kart", "plane"}) do
    local spec = SPECS[kind]
    local m = MODELS[kind](spec)
    m.animate = animate(spec)
    local boxes = {}
    for i, h in ipairs(spec.hulls) do boxes[i] = h end
    local name = sc.bodies.register {
        name = kind,
        display_name = spec.display,
        width = 2, height = 1.5,
        boxes = boxes,
        seats = spec.seats,
        camera = spec.camera,
        controls = CONTROLS,
        model = m,
        shadow = 0,
        tracking_range = spec.tracking or 160,
        on_tick = function(body) vehicle_tick(body, spec) end,
        on_interact = function(body, player, hand)
            -- an iron ingot mends it; anything else is left to the seats
            local p = sc.players.get(player.player)
            if p and p.held == "minecraft:iron_ingot" and hand == "main_hand" then
                local st = body.st
                if st and st.health < spec.health then
                    st.health = min(spec.health, st.health + spec.health * 0.25)
                    sc.players.take_held(player.player)
                    sc.world.play_sound("minecraft:block.anvil.use", body.x, body.y + 1, body.z, 0.5, 1.2, body.dimension)
                    return true
                end
            end
            return false
        end,
        on_hurt = function(body, info, amount)
            -- players break it up as they do a boat: a creative player at once, otherwise hit by hit
            local src = info.source
            if not src or not src.player then return false end
            for _, r in ipairs(body.riders or {}) do if r.id == src.id then return false end end
            local p = sc.players.get(src.player)
            body.data.hits = (body.data.hits or 0) + amount * 10
            if (p and p.game_mode == 1) or body.data.hits > 40 then
                if not (p and p.game_mode == 1) then sc.world.drop_item(body.x, body.y + 0.5, body.z, "vehicles:" .. kind, 1, body.dimension) end
                sc.bodies.remove(body.id)
            end
            return true
        end,
    }
    SPEC_BY_TYPE[name] = spec
end

-- ---------------------------------------------------------------- items, a tab, recipes

sc.creative.tab {name = "vehicles", display_name = "Vehicles", icon = "vehicles:car"}

local function place(kind)
    return function(e)
        if e.remote then return true end
        local p = e.player and sc.players.get(e.player)
        local yaw = p and p.yaw or 0
        local spec = SPECS[kind]
        sc.bodies.spawn("vehicles:" .. kind, e.x + 0.5, e.y + 1.0, e.z + 0.5, yaw, e.dimension)
        if e.player then sc.players.take_held(e.player, e.hand) end
        return true
    end
end
for _, kind in ipairs({"car", "truck", "kart", "plane"}) do
    sc.items.register {name = kind, texture = kind, max_stack = 1, creative_tab = "vehicles", on_use_block = place(kind)}
end

sc.recipes.shaped {result = "vehicles:car", pattern = {" G ", "IFI", "C C"},
    key = {G = "minecraft:glass_pane", I = "minecraft:iron_block", F = "minecraft:furnace", C = "minecraft:coal_block"}}
sc.recipes.shaped {result = "vehicles:truck", pattern = {"G  ", "IFI", "CIC"},
    key = {G = "minecraft:glass_pane", I = "minecraft:iron_block", F = "minecraft:furnace", C = "minecraft:coal_block"}}
sc.recipes.shaped {result = "vehicles:kart", pattern = {" L ", "IFI", "C C"},
    key = {L = "minecraft:lever", I = "minecraft:iron_ingot", F = "minecraft:furnace", C = "minecraft:coal_block"}}
sc.recipes.shaped {result = "vehicles:plane", pattern = {"WWW", "PFP", " I "},
    key = {W = "minecraft:iron_block", P = "minecraft:planks", F = "minecraft:furnace", I = "minecraft:iron_ingot"}}

-- ---------------------------------------------------------------- the HUD

local GEARS = {[-1] = "R", [0] = "N"}
sc.render.on("hud", function(draw)
    local b = sc.bodies.riding()
    if not b then return end
    local spec = SPEC_BY_TYPE[b.type]
    local s = b.sync
    if not spec or not s or #s == 0 then return end
    local x, y = draw.width - 152, draw.height - 64
    draw:rect(x - 2, y - 2, 150, 60, 0x90000000)
    local function line(i, text, color) draw:text(text, x, y + (i - 1) * 10, color or 0xFFFFFFFF) end
    local health = s[7] or 0
    if spec.kind == "plane" then
        local ias = (s[14] or 0) * 3.6
        line(1, ("%s"):format(spec.display), 0xFFE0C060)
        line(2, ("IAS %3.0f km/h  %3.0f kt"):format(ias, (s[14] or 0) * 1.944))
        line(3, ("ALT %4.0f m  AGL %4.0f m"):format(b.y, s[13] or 0))
        line(4, ("VS %+5.1f m/s  AOA %+4.1f"):format(s[12] or 0, (s[11] or 0) * 180 / pi))
        line(5, ("THR %3.0f%%  %4.0f rpm"):format((s[5] or 0) * 100, s[2] or 0))
        if (s[15] or 0) > 0 then line(6, "STALL", 0xFFFF3030) elseif health <= 0 then line(6, "ENGINE OUT", 0xFFFF3030)
        else line(6, (s[6] or 0) > 0 and "BRAKES" or "", 0xFFFFC040) end
    else
        local g = s[3] or 0
        local gear = GEARS[g] or tostring(floor(g + 0.5))
        line(1, ("%s"):format(spec.display), 0xFFE0C060)
        line(2, ("%3.0f km/h   %s %s"):format(abs(s[1] or 0) * 3.6, gear, (s[8] or 0) > 0 and "M" or "A"))
        local rpm = s[2] or 0
        line(3, ("%5.0f rpm"):format(rpm))
        local frac = clamp(rpm / spec.engine.redline, 0, 1.1)
        draw:rect(x + 60, y + 21, 80, 6, 0xFF303030)
        draw:rect(x + 60, y + 21, floor(80 * min(frac, 1)), 6, frac > 0.92 and 0xFFFF3030 or 0xFF40D040)
        line(4, ("health %3.0f%%"):format(health / spec.health * 100), health <= 0 and 0xFFFF3030 or 0xFFFFFFFF)
        local wet = s[#s] or 0
        if wet >= 1 then line(5, "FLOODED", 0xFF4080FF) elseif (s[6] or 0) > 0.05 then line(5, "BRAKE", 0xFFFFC040) end
    end
end)

-- ---------------------------------------------------------------- /vehicles: for scripts and tests
--   /vehicles spawn <car|truck|kart|plane> [x y z [yaw]]   one, in front of the sender (or there): its id
--   /vehicles enter [id]                                    the sender gets in (the nearest)
--   /vehicles drive <id|near> <throttle> <steer> <brake> [ticks] [reverse]
--   /vehicles fly <id|near> <throttle> <pitch> <roll> <yaw> [ticks] [brake]
--   /vehicles state <id|near>                               key=value numbers of its state
--   /vehicles clear                                         every vehicle within 64 blocks gone

local function nearest(ctx, arg)
    local id = tonumber(arg)
    if id then return sc.bodies.get(id) end
    local best, bd
    for _, b in ipairs(sc.bodies.list(false)) do
        local d = (b.x - (ctx.x or 0)) ^ 2 + (b.y - (ctx.y or 0)) ^ 2 + (b.z - (ctx.z or 0)) ^ 2
        if SPEC_BY_TYPE[b.type] and (not bd or d < bd) then best, bd = b, d end
    end
    return best
end

local function state_line(b)
    local spec = SPEC_BY_TYPE[b.type]
    local st = b.st
    if not st then return ("id=%d type=%s x=%.3f y=%.3f z=%.3f"):format(b.id, b.type, b.x, b.y, b.z) end
    local rb = st.rb
    local fx, fy, fz = rb:dir(0, 0, 1)
    local ux, uy, uz = rb:dir(0, 1, 0)
    local speed = sqrt(rb.vx * rb.vx + rb.vy * rb.vy + rb.vz * rb.vz)
    local contacts = 0
    for i = 1, #spec.wheels do if st.wheels[i].contact then contacts = contacts + 1 end end
    return ("id=%d type=%s yaw=%.2f x=%.3f y=%.3f z=%.3f vx=%.3f vy=%.3f vz=%.3f speed=%.3f forward=%.3f up=%.3f fwd_y=%.3f rpm=%.0f gear=%d " ..
            "throttle=%.2f health=%.1f aoa=%.2f stalled=%d wheels=%d agl=%.2f seal=%.2f sleep=%d lefty=%.3f in_f=%.2f in_s=%.2f pitch=%.3f riders=%d"):format(
        b.id, b.type, atan2(-fx, fz) * 180 / pi, b.x, b.y, b.z, rb.vx, rb.vy, rb.vz, speed, rb.vx * fx + rb.vy * fy + rb.vz * fz, uy, fy, st.rpm,
        st.gear or 0, st.throttle, st.health, (st.aoa or 0) * 180 / pi, st.stalled and 1 or 0, contacts, st.agl or -1, st.seal, st.sleep,
        select(2, rb:dir(1, 0, 0)), b.input and b.input.forward or 0, b.input and b.input.strafe or 0, st.defl.pitch, #(b.riders or {}))
end

sc.commands.register {
    name = "vehicles",
    usage = "/vehicles <spawn|enter|drive|fly|state|clear> ...",
    permission = 2,
    run = function(ctx)
        local a = ctx.args
        local what = a[1]
        if what == "spawn" then
            local kind = a[2] or "car"
            if not SPECS[kind] then return "no vehicle called " .. kind end
            local x, y, z, yaw = tonumber(a[3]), tonumber(a[4]), tonumber(a[5]), tonumber(a[6])
            if not x then
                local p = ctx.player and sc.players.get(ctx.player)
                yaw = p and p.yaw or 0
                local r = yaw * pi / 180
                x, y, z = (ctx.x or 0) - sin(r) * 5, ctx.y or 64, (ctx.z or 0) + cos(r) * 5
            end
            local id = sc.bodies.spawn("vehicles:" .. kind, x, y, z, yaw or 0, ctx.dimension)
            return ("id %d"):format(id)
        elseif what == "enter" then
            local b = nearest(ctx, a[2])
            if not b or not ctx.player then return "nothing to enter" end
            return sc.bodies.mount(b.id, ctx.player) and ("in %d"):format(b.id) or "it is full"
        elseif what == "drive" or what == "fly" then
            local b = nearest(ctx, a[2])
            if not b then return "no vehicle" end
            local st = b.st or new_state(b, SPEC_BY_TYPE[b.type])
            if what == "drive" then
                st.auto = {throttle = tonumber(a[3]) or 0, steer = tonumber(a[4]) or 0, brake = tonumber(a[5]) or 0,
                           ticks = tonumber(a[6]) or 100, reverse = a[7] == "reverse"}
            else
                st.auto = {throttle = tonumber(a[3]) or 0, pitch = tonumber(a[4]) or 0, roll = tonumber(a[5]) or 0,
                           yaw = tonumber(a[6]) or 0, ticks = tonumber(a[7]) or 100, brake = a[8] == "brake" and 1 or 0}
            end
            st.sleep = 0
            return ("driving %d"):format(b.id)
        elseif what == "state" then
            local b = nearest(ctx, a[2])
            if not b then return "no vehicle" end
            return state_line(b)
        elseif what == "clear" then
            local n = 0
            for _, b in ipairs(sc.bodies.list(false)) do
                if SPEC_BY_TYPE[b.type] and (b.x - (ctx.x or 0)) ^ 2 + (b.z - (ctx.z or 0)) ^ 2 < 64 * 64 then
                    sc.bodies.remove(b.id); n = n + 1
                end
            end
            return ("%d removed"):format(n)
        end
        return "/vehicles <spawn|enter|drive|fly|state|clear>"
    end,
}

sc.on("ready", function() sc.log("vehicles ready: " .. table.concat(sc.bodies.types(), ", ")) end)
