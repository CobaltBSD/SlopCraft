-- mod_lua_body.lua - sc.physics, the Lua half of the bodies API (mod_lua_body.c; manual ch. 19, "Bodies and vehicles").
--
-- Rigid bodies for a mod's sc.bodies, or for anything else that moves as one:
--
--   a mass and an inertia tensor     diagonal in the body's own axes (given, or a solid box's), and a centre of mass
--                                    anywhere in the body; the world inverse inertia R I^-1 R^T kept with the pose
--   a pose and its velocities        the centre of mass, an orientation quaternion, linear and angular velocity;
--                                    forces and torques gathered over a step and integrated semi-implicitly (the
--                                    velocities first, then the pose with them), the gyroscopic term included
--   hulls                            oriented boxes in body coordinates, colliding with the world's block boxes,
--                                    with other bodies' hulls and with entities: a separating-axis test (15 axes),
--                                    contact points from the corners of each box inside the other, sequential
--                                    impulses with Coulomb friction and restitution, then a positional correction
--   the world, once a tick           body:gather(dt) takes the block boxes and liquids round the hulls' sweep over
--                                    the tick from sc.world.collision_boxes / liquids into the body's own tables;
--                                    every sub-step after reads only those (rays, contacts, buoyancy)
--   rays                             body:raycast against the gathered boxes (a wheel's suspension, a probe)
--   buoyancy                         sample points with a volume each: Archimedes' force and the liquid's drag
--
-- Units: metres (a block is one), seconds, kilograms, newtons, radians. Body coordinates are sc.bodies' own: x left,
-- y up, z forward, about the entity's position (the body's origin, which need not be the centre of mass).
--
-- Nothing here runs unless a mod calls it, and nothing here allocates in a step: a body keeps its scratch tables.
--
-- Called once with sc (the real table, before any mod's proxy); returns the library.
local sc = ...
local sqrt, abs, min, max, floor, huge = math.sqrt, math.abs, math.min, math.max, math.floor, math.huge
local world = sc.world

local P = {G = 9.81, WATER = 1000.0, LAVA = 3100.0, AIR = 1.225}

-- ---------------------------------------------------------------- quaternions (x, y, z, w)

function P.quat_mul(ax, ay, az, aw, bx, by, bz, bw)
    return aw * bx + ax * bw + ay * bz - az * by,
           aw * by - ax * bz + ay * bw + az * bx,
           aw * bz + ax * by - ay * bx + az * bw,
           aw * bw - ax * bx - ay * by - az * bz
end

function P.quat_axis(x, y, z, angle)
    local l = sqrt(x * x + y * y + z * z)
    if l < 1e-12 then return 0, 0, 0, 1 end
    local s = math.sin(angle * 0.5) / l
    return x * s, y * s, z * s, math.cos(angle * 0.5)
end

-- the orientation of an entity of that yaw (degrees, Minecraft's: 0 faces south, +z), level
function P.quat_from_yaw(yaw)
    return P.quat_axis(0, 1, 0, -yaw * math.pi / 180)
end

-- v rotated by q
function P.quat_rotate(qx, qy, qz, qw, vx, vy, vz)
    local tx = 2 * (qy * vz - qz * vy)
    local ty = 2 * (qz * vx - qx * vz)
    local tz = 2 * (qx * vy - qy * vx)
    return vx + qw * tx + (qy * tz - qz * ty), vy + qw * ty + (qz * tx - qx * tz), vz + qw * tz + (qx * ty - qy * tx)
end

-- ---------------------------------------------------------------- bodies

local Body = {}
Body.__index = Body
P.Body = Body

local function num(t, k, d) local v = t and t[k]; return type(v) == "number" and v or d end

-- P.body{mass, inertia = {ix, iy, iz} | size = {w, h, l}, com = {x, y, z}, hulls = {{x0, y0, z0, x1, y1, z1}, ...},
--        friction, restitution, gravity, linear_damping, angular_damping, max_spin}
function P.body(def)
    def = def or {}
    local b = setmetatable({}, Body)
    local m = num(def, "mass", 1000)
    assert(m > 0, "a body's mass must be above 0")
    b.mass, b.inv_mass = m, 1 / m
    local ix, iy, iz
    if type(def.inertia) == "table" then
        ix, iy, iz = def.inertia[1], def.inertia[2], def.inertia[3]
    else
        local s = def.size or {1, 1, 1}
        local w, h, l = s[1], s[2], s[3]
        ix, iy, iz = m / 12 * (h * h + l * l), m / 12 * (w * w + l * l), m / 12 * (w * w + h * h)
    end
    assert(ix > 0 and iy > 0 and iz > 0, "a body's inertia must be above 0 on every axis")
    b.ix, b.iy, b.iz = ix, iy, iz
    b.iix, b.iiy, b.iiz = 1 / ix, 1 / iy, 1 / iz
    local c = def.com or {0, 0, 0}
    b.comx, b.comy, b.comz = c[1], c[2], c[3]
    b.friction = num(def, "friction", 0.6)
    b.restitution = num(def, "restitution", 0.15)
    b.gravity = num(def, "gravity", P.G)
    b.linear_damping = num(def, "linear_damping", 0.0)
    b.angular_damping = num(def, "angular_damping", 0.02)
    b.max_spin = num(def, "max_spin", 25.0)
    -- hulls as centre and half extents, about the centre of mass
    b.hulls = {}
    for i, h in ipairs(def.hulls or {}) do
        local x0, y0, z0, x1, y1, z1 = min(h[1], h[4]), min(h[2], h[5]), min(h[3], h[6]), max(h[1], h[4]), max(h[2], h[5]), max(h[3], h[6])
        b.hulls[i] = {(x0 + x1) / 2 - b.comx, (y0 + y1) / 2 - b.comy, (z0 + z1) / 2 - b.comz, (x1 - x0) / 2, (y1 - y0) / 2, (z1 - z0) / 2,
                      friction = h.friction, restitution = h.restitution}
    end
    b.x, b.y, b.z = 0, 0, 0
    b.qx, b.qy, b.qz, b.qw = 0, 0, 0, 1
    b.vx, b.vy, b.vz, b.wx, b.wy, b.wz = 0, 0, 0, 0, 0, 0
    b.fx, b.fy, b.fz, b.tx, b.ty, b.tz = 0, 0, 0, 0, 0, 0
    -- the gathered world and the scratch of a step
    b.boxes, b.nb, b.liquids, b.nl, b.columns = {}, 0, {}, 0, {}
    b.obb, b.other, b.contacts = {}, {}, {}
    b.dim = def.dimension
    b:update()
    return b
end

-- the rotation matrix of the orientation and the world inverse inertia, after the orientation changed
function Body:update()
    local x, y, z, w = self.qx, self.qy, self.qz, self.qw
    local n = sqrt(x * x + y * y + z * z + w * w)
    if not (n > 1e-9) or n ~= n then x, y, z, w = 0, 0, 0, 1 else x, y, z, w = x / n, y / n, z / n, w / n end
    self.qx, self.qy, self.qz, self.qw = x, y, z, w
    local r00, r01, r02 = 1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)
    local r10, r11, r12 = 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)
    local r20, r21, r22 = 2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)
    self.r00, self.r01, self.r02, self.r10, self.r11, self.r12, self.r20, self.r21, self.r22 = r00, r01, r02, r10, r11, r12, r20, r21, r22
    local a, b, c = self.iix, self.iiy, self.iiz
    self.i00 = r00 * r00 * a + r01 * r01 * b + r02 * r02 * c
    self.i01 = r00 * r10 * a + r01 * r11 * b + r02 * r12 * c
    self.i02 = r00 * r20 * a + r01 * r21 * b + r02 * r22 * c
    self.i11 = r10 * r10 * a + r11 * r11 * b + r12 * r12 * c
    self.i12 = r10 * r20 * a + r11 * r21 * b + r12 * r22 * c
    self.i22 = r20 * r20 * a + r21 * r21 * b + r22 * r22 * c
end

-- body coordinates (about the origin) -> world, and back
function Body:point(lx, ly, lz)
    lx, ly, lz = lx - self.comx, ly - self.comy, lz - self.comz
    return self.x + self.r00 * lx + self.r01 * ly + self.r02 * lz,
           self.y + self.r10 * lx + self.r11 * ly + self.r12 * lz,
           self.z + self.r20 * lx + self.r21 * ly + self.r22 * lz
end
function Body:dir(lx, ly, lz)
    return self.r00 * lx + self.r01 * ly + self.r02 * lz, self.r10 * lx + self.r11 * ly + self.r12 * lz,
           self.r20 * lx + self.r21 * ly + self.r22 * lz
end
function Body:local_dir(x, y, z)
    return self.r00 * x + self.r10 * y + self.r20 * z, self.r01 * x + self.r11 * y + self.r21 * z,
           self.r02 * x + self.r12 * y + self.r22 * z
end
function Body:local_point(x, y, z)
    local lx, ly, lz = self:local_dir(x - self.x, y - self.y, z - self.z)
    return lx + self.comx, ly + self.comy, lz + self.comz
end

-- I^-1 v in world axes
local function iinv(b, x, y, z)
    return b.i00 * x + b.i01 * y + b.i02 * z, b.i01 * x + b.i11 * y + b.i12 * z, b.i02 * x + b.i12 * y + b.i22 * z
end
Body.inv_inertia = iinv

function Body:velocity_at(px, py, pz)
    local rx, ry, rz = px - self.x, py - self.y, pz - self.z
    return self.vx + self.wy * rz - self.wz * ry, self.vy + self.wz * rx - self.wx * rz, self.vz + self.wx * ry - self.wy * rx
end

-- a force in world axes, at a world point (at the centre of mass without one)
function Body:force(fx, fy, fz, px, py, pz)
    self.fx, self.fy, self.fz = self.fx + fx, self.fy + fy, self.fz + fz
    if px then
        local rx, ry, rz = px - self.x, py - self.y, pz - self.z
        self.tx = self.tx + ry * fz - rz * fy
        self.ty = self.ty + rz * fx - rx * fz
        self.tz = self.tz + rx * fy - ry * fx
    end
end
function Body:torque(tx, ty, tz) self.tx, self.ty, self.tz = self.tx + tx, self.ty + ty, self.tz + tz end

function Body:impulse(jx, jy, jz, px, py, pz)
    local im = self.inv_mass
    self.vx, self.vy, self.vz = self.vx + jx * im, self.vy + jy * im, self.vz + jz * im
    if px then
        local rx, ry, rz = px - self.x, py - self.y, pz - self.z
        local ax, ay, az = iinv(self, ry * jz - rz * jy, rz * jx - rx * jz, rx * jy - ry * jx)
        self.wx, self.wy, self.wz = self.wx + ax, self.wy + ay, self.wz + az
    end
end

-- 1 / the mass the body has against a push along n at world point p
function Body:mass_along(nx, ny, nz, px, py, pz)
    local rx, ry, rz = px - self.x, py - self.y, pz - self.z
    local cx, cy, cz = ry * nz - rz * ny, rz * nx - rx * nz, rx * ny - ry * nx
    local ax, ay, az = iinv(self, cx, cy, cz)
    return self.inv_mass + (ay * rz - az * ry) * nx + (az * rx - ax * rz) * ny + (ax * ry - ay * rx) * nz
end

-- one step: the velocities from the forces (and gravity), then the pose from the velocities
function Body:integrate(dt)
    local im = self.inv_mass
    local vx, vy, vz = self.vx + self.fx * im * dt, self.vy + (self.fy * im - self.gravity) * dt, self.vz + self.fz * im * dt
    local ld = self.linear_damping
    if ld > 0 then local k = max(0, 1 - ld * dt); vx, vy, vz = vx * k, vy * k, vz * k end
    -- angular: I dw/dt = tau - w x (I w), in world axes (I w through the body's axes)
    local wx, wy, wz = self.wx, self.wy, self.wz
    local lx, ly, lz = self:local_dir(wx, wy, wz)
    local hx, hy, hz = self:dir(lx * self.ix, ly * self.iy, lz * self.iz)
    local tx = self.tx - (wy * hz - wz * hy)
    local ty = self.ty - (wz * hx - wx * hz)
    local tz = self.tz - (wx * hy - wy * hx)
    local ax, ay, az = iinv(self, tx, ty, tz)
    wx, wy, wz = wx + ax * dt, wy + ay * dt, wz + az * dt
    local ad = self.angular_damping
    if ad > 0 then local k = max(0, 1 - ad * dt); wx, wy, wz = wx * k, wy * k, wz * k end
    local ws = sqrt(wx * wx + wy * wy + wz * wz)
    if ws > self.max_spin then local k = self.max_spin / ws; wx, wy, wz = wx * k, wy * k, wz * k end
    self.vx, self.vy, self.vz, self.wx, self.wy, self.wz = vx, vy, vz, wx, wy, wz
    self.x, self.y, self.z = self.x + vx * dt, self.y + vy * dt, self.z + vz * dt
    local qx, qy, qz, qw = self.qx, self.qy, self.qz, self.qw
    local h = 0.5 * dt
    self.qx = qx + h * (wx * qw + wy * qz - wz * qy)
    self.qy = qy + h * (wy * qw + wz * qx - wx * qz)
    self.qz = qz + h * (wz * qw + wx * qy - wy * qx)
    self.qw = qw - h * (wx * qx + wy * qy + wz * qz)
    self.fx, self.fy, self.fz, self.tx, self.ty, self.tz = 0, 0, 0, 0, 0, 0
    self:update()
end

-- the pose of an sc.bodies table (its origin, orientation and velocities), and back into one
function Body:from(t)
    self.qx, self.qy, self.qz, self.qw = t.qx or 0, t.qy or 0, t.qz or 0, t.qw or 1
    self:update()
    local cx, cy, cz = self:dir(self.comx, self.comy, self.comz)
    self.x, self.y, self.z = t.x + cx, t.y + cy, t.z + cz
    self.vx, self.vy, self.vz = t.vx or 0, t.vy or 0, t.vz or 0
    self.wx, self.wy, self.wz = t.wx or 0, t.wy or 0, t.wz or 0
    return self
end
function Body:to(t)
    local cx, cy, cz = self:dir(self.comx, self.comy, self.comz)
    t.x, t.y, t.z = self.x - cx, self.y - cy, self.z - cz
    t.qx, t.qy, t.qz, t.qw = self.qx, self.qy, self.qz, self.qw
    t.vx, t.vy, t.vz = self.vx, self.vy, self.vz
    t.wx, t.wy, t.wz = self.wx, self.wy, self.wz
    return t
end

-- the hulls' world bounding box (and its sweep by the velocity over dt), as 6 numbers
function Body:bounds(dt, margin)
    margin = margin or 0
    local x0, y0, z0, x1, y1, z1 = huge, huge, huge, -huge, -huge, -huge
    for i = 1, #self.hulls do
        local h = self.hulls[i]
        local cx, cy, cz = self:dir(h[1], h[2], h[3])
        cx, cy, cz = cx + self.x, cy + self.y, cz + self.z
        local ex = abs(self.r00) * h[4] + abs(self.r01) * h[5] + abs(self.r02) * h[6]
        local ey = abs(self.r10) * h[4] + abs(self.r11) * h[5] + abs(self.r12) * h[6]
        local ez = abs(self.r20) * h[4] + abs(self.r21) * h[5] + abs(self.r22) * h[6]
        x0, y0, z0 = min(x0, cx - ex), min(y0, cy - ey), min(z0, cz - ez)
        x1, y1, z1 = max(x1, cx + ex), max(y1, cy + ey), max(z1, cz + ez)
    end
    if x0 == huge then x0, y0, z0, x1, y1, z1 = self.x, self.y, self.z, self.x, self.y, self.z end
    if dt and dt > 0 then
        local sx, sy, sz = self.vx * dt, self.vy * dt, self.vz * dt
        if sx < 0 then x0 = x0 + sx else x1 = x1 + sx end
        if sy < 0 then y0 = y0 + sy else y1 = y1 + sy end
        if sz < 0 then z0 = z0 + sz else z1 = z1 + sz end
    end
    return x0 - margin, y0 - margin, z0 - margin, x1 + margin, y1 + margin, z1 + margin
end

-- the world round the body for the next dt: block boxes and liquids in the hulls' sweep grown by margin and by
-- extra below (a wheel's reach); returns the number of boxes. A sweep larger than a query may be is clipped round
-- the body (a body that fast moves further than its sub-steps can follow anyway).
function Body:gather(dt, margin, below, dim)
    local x0, y0, z0, x1, y1, z1 = self:bounds(dt, margin or 0.5)
    y0 = y0 - (below or 0)
    local function clip(a, b, c) if b - a > 60 then return c - 30, c + 30 end return a, b end
    x0, x1 = clip(x0, x1, self.x); y0, y1 = clip(y0, y1, self.y); z0, z1 = clip(z0, z1, self.z)
    dim = dim or self.dim
    self.nb = world.collision_boxes(x0, y0, z0, x1, y1, z1, self.boxes, dim)
    local n = world.liquids(x0, y0, z0, x1, y1, z1, self.liquids, dim)
    self.nl = n
    -- the liquids by column: the top of the highest and the bottom of the lowest liquid block
    local cols = self.columns
    for k in pairs(cols) do cols[k] = nil end
    local lq = self.liquids
    for i = 0, n - 1 do
        local bx, by, bz, top, kind = lq[i * 5 + 1], lq[i * 5 + 2], lq[i * 5 + 3], lq[i * 5 + 4], lq[i * 5 + 5]
        local key = bx * 65536 + bz
        local c = cols[key]
        if not c then cols[key] = {by, top, kind}
        else
            if by < c[1] then c[1] = by end
            if top > c[2] then c[2] = top; c[3] = kind end
        end
    end
    return self.nb
end

-- the liquid at a world point: its surface's height above the point (0 when the point is dry) and its kind (1 water,
-- 2 lava)
function Body:liquid_at(px, py, pz)
    if self.nl == 0 then return 0, 0 end
    local c = self.columns[floor(px) * 65536 + floor(pz)]
    if not c or py < c[1] or py >= c[2] then return 0, 0 end
    return c[2] - py, c[3]
end

-- a ray from o along d (a unit vector) against the gathered boxes: the distance to the first hit within len, the
-- hit face's normal, and the hit box's slipperiness; nil when nothing is hit
function Body:raycast(ox, oy, oz, dx, dy, dz, len)
    local bx = self.boxes
    local best, bnx, bny, bnz, bslip = len, 0, 0, 0, 0.6
    local hit = false
    local ix = dx ~= 0 and 1 / dx or huge
    local iy = dy ~= 0 and 1 / dy or huge
    local iz = dz ~= 0 and 1 / dz or huge
    for i = 0, self.nb - 1 do
        local o = i * 8
        local t0, t1, ax = 0, best, 0
        local a, b
        -- x slab
        if dx ~= 0 then
            a, b = (bx[o + 1] - ox) * ix, (bx[o + 4] - ox) * ix
            if a > b then a, b = b, a end
            if a > t0 then t0, ax = a, 1 end
            if b < t1 then t1 = b end
        elseif ox < bx[o + 1] or ox > bx[o + 4] then t1 = -1 end
        if t0 <= t1 then
            if dy ~= 0 then
                a, b = (bx[o + 2] - oy) * iy, (bx[o + 5] - oy) * iy
                if a > b then a, b = b, a end
                if a > t0 then t0, ax = a, 2 end
                if b < t1 then t1 = b end
            elseif oy < bx[o + 2] or oy > bx[o + 5] then t1 = -1 end
            if t0 <= t1 then
                if dz ~= 0 then
                    a, b = (bx[o + 3] - oz) * iz, (bx[o + 6] - oz) * iz
                    if a > b then a, b = b, a end
                    if a > t0 then t0, ax = a, 3 end
                    if b < t1 then t1 = b end
                elseif oz < bx[o + 3] or oz > bx[o + 6] then t1 = -1 end
                if t0 <= t1 and t0 < best and ax ~= 0 then
                    best, hit, bslip = t0, true, bx[o + 7]
                    bnx, bny, bnz = 0, 0, 0
                    if ax == 1 then bnx = dx > 0 and -1 or 1 elseif ax == 2 then bny = dy > 0 and -1 or 1 else bnz = dz > 0 and -1 or 1 end
                end
            end
        end
    end
    if not hit then return nil end
    return best, bnx, bny, bnz, bslip
end

-- ---------------------------------------------------------------- the separating-axis test
-- An oriented box is 15 numbers: centre (1-3), the three unit axes (4-6, 7-9, 10-12), half extents (13-15).

local function obb_of_hull(b, h, o)
    o[1], o[2], o[3] = b.x + b.r00 * h[1] + b.r01 * h[2] + b.r02 * h[3], b.y + b.r10 * h[1] + b.r11 * h[2] + b.r12 * h[3],
                       b.z + b.r20 * h[1] + b.r21 * h[2] + b.r22 * h[3]
    o[4], o[5], o[6] = b.r00, b.r10, b.r20
    o[7], o[8], o[9] = b.r01, b.r11, b.r21
    o[10], o[11], o[12] = b.r02, b.r12, b.r22
    o[13], o[14], o[15] = h[4], h[5], h[6]
    return o
end
local function obb_of_box(x0, y0, z0, x1, y1, z1, o)
    o[1], o[2], o[3] = (x0 + x1) * 0.5, (y0 + y1) * 0.5, (z0 + z1) * 0.5
    o[4], o[5], o[6], o[7], o[8], o[9], o[10], o[11], o[12] = 1, 0, 0, 0, 1, 0, 0, 0, 1
    o[13], o[14], o[15] = (x1 - x0) * 0.5, (y1 - y0) * 0.5, (z1 - z0) * 0.5
    return o
end
P.obb_of_box = obb_of_box

-- the projection radius of box o on axis l
local function radius(o, lx, ly, lz)
    return o[13] * abs(lx * o[4] + ly * o[5] + lz * o[6]) + o[14] * abs(lx * o[7] + ly * o[8] + lz * o[9]) +
           o[15] * abs(lx * o[10] + ly * o[11] + lz * o[12])
end

-- the faces of a whole block (the mask of sc.world.collision_boxes): down, up, north, south, west, east
local function covered(mask, nx, ny, nz)
    if mask == 0 then return false end
    local ax, ay, az = abs(nx), abs(ny), abs(nz)
    local bit
    if ay >= ax and ay >= az then bit = ny < 0 and 1 or 2
    elseif az >= ax then bit = nz < 0 and 4 or 8
    else bit = nx < 0 and 16 or 32 end
    return floor(mask / bit) % 2 == 1
end

-- A against B: nil when apart, else the depth and the unit normal pointing from A towards B (the way to push B)
local function sat(A, B, mask)
    local dx, dy, dz = B[1] - A[1], B[2] - A[2], B[3] - A[3]
    local best, bx, by, bz = huge, 0, 0, 0
    local fallback, fx, fy, fz = huge, 0, 0, 0
    for k = 0, 14 do
        local lx, ly, lz
        if k < 3 then lx, ly, lz = A[4 + k * 3], A[5 + k * 3], A[6 + k * 3]
        elseif k < 6 then local j = k - 3; lx, ly, lz = B[4 + j * 3], B[5 + j * 3], B[6 + j * 3]
        else
            local i, j = floor((k - 6) / 3), (k - 6) % 3
            local ax, ay, az = A[4 + i * 3], A[5 + i * 3], A[6 + i * 3]
            local cx, cy, cz = B[4 + j * 3], B[5 + j * 3], B[6 + j * 3]
            lx, ly, lz = ay * cz - az * cy, az * cx - ax * cz, ax * cy - ay * cx
        end
        local len = sqrt(lx * lx + ly * ly + lz * lz)
        if len > 1e-5 then
            lx, ly, lz = lx / len, ly / len, lz / len
            local d = dx * lx + dy * ly + dz * lz
            local ov = radius(A, lx, ly, lz) + radius(B, lx, ly, lz) - abs(d)
            if ov < 0 then return nil end
            if d < 0 then lx, ly, lz = -lx, -ly, -lz end
            -- an edge axis must win by a margin (a face is the steadier contact)
            local score = k >= 6 and ov * 1.05 + 0.002 or ov
            if covered(mask, lx, ly, lz) then
                if score < fallback then fallback, fx, fy, fz = score, lx, ly, lz end
            elseif score < best then
                best, bx, by, bz = score, lx, ly, lz
            end
        end
    end
    if best == huge then best, bx, by, bz = fallback, fx, fy, fz end
    if best == huge then return nil end
    -- the depth along the chosen normal itself (the score was biased)
    local d = dx * bx + dy * by + dz * bz
    return radius(A, bx, by, bz) + radius(B, bx, by, bz) - d, bx, by, bz
end
P.sat = sat

-- the corners of S inside T (grown by tol): each with its depth along n (n from T towards S, or from S towards T
-- when flip), appended to the contact list c from index nc; returns the new count
local SX, SY, SZ = {-1, 1, -1, 1, -1, 1, -1, 1}, {-1, -1, 1, 1, -1, -1, 1, 1}, {-1, -1, -1, -1, 1, 1, 1, 1}
local function corners_inside(S, T, nx, ny, nz, flip, c, nc, tol, cap)
    -- T's support along -n (flip: +n): the plane the corners are measured from
    local tn = T[1] * nx + T[2] * ny + T[3] * nz
    local rt = radius(T, nx, ny, nz)
    for k = 1, 8 do
        if nc >= cap then break end
        local a, b, d = SX[k] * S[13], SY[k] * S[14], SZ[k] * S[15]
        local px = S[1] + S[4] * a + S[7] * b + S[10] * d
        local py = S[2] + S[5] * a + S[8] * b + S[11] * d
        local pz = S[3] + S[6] * a + S[9] * b + S[12] * d
        local rx, ry, rz = px - T[1], py - T[2], pz - T[3]
        if abs(rx * T[4] + ry * T[5] + rz * T[6]) <= T[13] + tol and abs(rx * T[7] + ry * T[8] + rz * T[9]) <= T[14] + tol and
           abs(rx * T[10] + ry * T[11] + rz * T[12]) <= T[15] + tol then
            local pn = px * nx + py * ny + pz * nz
            local depth = flip and (pn - (tn - rt)) or ((tn + rt) - pn)
            if depth > 0 then
                local o = nc * 4
                c[o + 1], c[o + 2], c[o + 3], c[o + 4] = px, py, pz, depth
                nc = nc + 1
            end
        end
    end
    return nc
end

-- the contacts of B (pushed along n, away from A) against A; returns the count of points written to pts
local function contact_points(A, B, depth, nx, ny, nz, pts)
    local n = corners_inside(B, A, nx, ny, nz, false, pts, 0, 0.01, 8)
    n = corners_inside(A, B, nx, ny, nz, true, pts, n, 0.01, 12)
    if n == 0 then
        -- edge against edge: B's deepest point
        local s4 = (B[4] * nx + B[5] * ny + B[6] * nz) > 0 and -1 or 1
        local s7 = (B[7] * nx + B[8] * ny + B[9] * nz) > 0 and -1 or 1
        local s10 = (B[10] * nx + B[11] * ny + B[12] * nz) > 0 and -1 or 1
        pts[1] = B[1] + (B[4] * s4 * B[13] + B[7] * s7 * B[14] + B[10] * s10 * B[15]) + nx * depth * 0.5
        pts[2] = B[2] + (B[5] * s4 * B[13] + B[8] * s7 * B[14] + B[11] * s10 * B[15]) + ny * depth * 0.5
        pts[3] = B[3] + (B[6] * s4 * B[13] + B[9] * s7 * B[14] + B[12] * s10 * B[15]) + nz * depth * 0.5
        pts[4] = depth
        n = 1
    end
    return n
end

-- ---------------------------------------------------------------- the contact solver
-- A contact is 16 numbers in body.contacts: point (1-3), normal (4-6), depth (7), the other body's index or 0 (8),
-- normal impulse so far (9), tangent impulse so far (10-12), friction (13), the normal velocity aimed for (14),
-- the effective mass along n (15).

local PTS = {}
local OTHER = {}

local function add_contacts(self, A, B, depth, nx, ny, nz, other, fr, rest)
    local n = contact_points(A, B, depth, nx, ny, nz, PTS)
    local c, nc = self.contacts, self.nc
    for i = 0, n - 1 do
        if nc >= 64 then break end
        local o = nc * 16
        local px, py, pz = PTS[i * 4 + 1], PTS[i * 4 + 2], PTS[i * 4 + 3]
        c[o + 1], c[o + 2], c[o + 3], c[o + 4], c[o + 5], c[o + 6], c[o + 7] = px, py, pz, nx, ny, nz, PTS[i * 4 + 4]
        c[o + 8] = other
        c[o + 9], c[o + 10], c[o + 11], c[o + 12] = 0, 0, 0, 0
        c[o + 13] = fr
        -- the relative velocity along n now, for the bounce
        local vx, vy, vz = self:velocity_at(px, py, pz)
        local k = self:mass_along(nx, ny, nz, px, py, pz)
        local ob = other > 0 and OTHER[other] or nil
        if ob then
            local ux, uy, uz = ob:velocity_at(px, py, pz)
            vx, vy, vz = vx - ux, vy - uy, vz - uz
            k = k + ob:mass_along(nx, ny, nz, px, py, pz)
        end
        local vn = vx * nx + vy * ny + vz * nz
        c[o + 14] = vn < -1.0 and -rest * vn or 0
        c[o + 15] = k
        if vn < self.impact then self.impact = vn end
        nc = nc + 1
    end
    self.nc = nc
end

local function solve(self, iterations, dt)
    local c, nc = self.contacts, self.nc
    for _ = 1, iterations do
        for i = 0, nc - 1 do
            local o = i * 16
            local px, py, pz, nx, ny, nz = c[o + 1], c[o + 2], c[o + 3], c[o + 4], c[o + 5], c[o + 6]
            local ob = c[o + 8] > 0 and OTHER[c[o + 8]] or nil
            local vx, vy, vz = self:velocity_at(px, py, pz)
            if ob then local ux, uy, uz = ob:velocity_at(px, py, pz); vx, vy, vz = vx - ux, vy - uy, vz - uz end
            local vn = vx * nx + vy * ny + vz * nz
            -- normal: the accumulated impulse stays a push
            local acc = c[o + 9]
            local jn = max(acc + (c[o + 14] - vn) / c[o + 15], 0)
            local dj = jn - acc
            c[o + 9] = jn
            if dj ~= 0 then
                self:impulse(nx * dj, ny * dj, nz * dj, px, py, pz)
                if ob then ob:impulse(-nx * dj, -ny * dj, -nz * dj, px, py, pz) end
            end
            -- friction: the tangent impulse within the friction cone of the normal one
            vx, vy, vz = self:velocity_at(px, py, pz)
            if ob then local ux, uy, uz = ob:velocity_at(px, py, pz); vx, vy, vz = vx - ux, vy - uy, vz - uz end
            vn = vx * nx + vy * ny + vz * nz
            local tx, ty, tz = vx - vn * nx, vy - vn * ny, vz - vn * nz
            local vt = sqrt(tx * tx + ty * ty + tz * tz)
            if vt > 1e-6 then
                tx, ty, tz = tx / vt, ty / vt, tz / vt
                local kt = self:mass_along(tx, ty, tz, px, py, pz)
                if ob then kt = kt + ob:mass_along(tx, ty, tz, px, py, pz) end
                local ax, ay, az = c[o + 10] - tx * vt / kt, c[o + 11] - ty * vt / kt, c[o + 12] - tz * vt / kt
                local lim = c[o + 13] * jn
                local al = sqrt(ax * ax + ay * ay + az * az)
                if al > lim then local s = lim / al; ax, ay, az = ax * s, ay * s, az * s end
                local djx, djy, djz = ax - c[o + 10], ay - c[o + 11], az - c[o + 12]
                c[o + 10], c[o + 11], c[o + 12] = ax, ay, az
                self:impulse(djx, djy, djz, px, py, pz)
                if ob then ob:impulse(-djx, -djy, -djz, px, py, pz) end
            end
        end
    end
    -- the positional correction: per axis, the largest push any contact wants (contacts with the same normal
    -- against a run of blocks do not add up), shared with the other body by inverse mass
    local pxp, pxn, pyp, pyn, pzp, pzn = 0, 0, 0, 0, 0, 0
    local slop = 0.005
    for i = 0, nc - 1 do
        local o = i * 16
        local d = c[o + 7] - slop
        if d > 0 then
            local ob = c[o + 8] > 0 and OTHER[c[o + 8]] or nil
            local share = ob and self.inv_mass / (self.inv_mass + ob.inv_mass) or 1
            local k = d * 0.8 * share
            local x, y, z = c[o + 4] * k, c[o + 5] * k, c[o + 6] * k
            if x > pxp then pxp = x elseif x < pxn then pxn = x end
            if y > pyp then pyp = y elseif y < pyn then pyn = y end
            if z > pzp then pzp = z elseif z < pzn then pzn = z end
            if ob then
                local s2 = (1 - share) * 0.8 * d
                ob.x, ob.y, ob.z = ob.x - c[o + 4] * s2, ob.y - c[o + 5] * s2, ob.z - c[o + 6] * s2
            end
        end
    end
    self.x, self.y, self.z = self.x + pxp + pxn, self.y + pyp + pyn, self.z + pzp + pzn
end

-- the hulls against the gathered block boxes, solved: returns the number of contacts and the hardest impact (the
-- largest closing speed along a contact's normal, m/s, 0 for none)
function Body:collide(iterations)
    self.nc, self.impact = 0, 0
    local A, B, bx = self.other, self.obb, self.boxes
    local hulls = self.hulls
    local fr0, re0 = self.friction, self.restitution
    for h = 1, #hulls do
        local hull = hulls[h]
        obb_of_hull(self, hull, B)
        local ex = abs(B[4]) * B[13] + abs(B[7]) * B[14] + abs(B[10]) * B[15]
        local ey = abs(B[5]) * B[13] + abs(B[8]) * B[14] + abs(B[11]) * B[15]
        local ez = abs(B[6]) * B[13] + abs(B[9]) * B[14] + abs(B[12]) * B[15]
        local hx0, hx1, hy0, hy1, hz0, hz1 = B[1] - ex, B[1] + ex, B[2] - ey, B[2] + ey, B[3] - ez, B[3] + ez
        local fr = hull.friction or fr0
        for i = 0, self.nb - 1 do
            local o = i * 8
            if bx[o + 4] > hx0 and bx[o + 1] < hx1 and bx[o + 5] > hy0 and bx[o + 2] < hy1 and bx[o + 6] > hz0 and bx[o + 3] < hz1 then
                obb_of_box(bx[o + 1], bx[o + 2], bx[o + 3], bx[o + 4], bx[o + 5], bx[o + 6], A)
                local depth, nx, ny, nz = sat(A, B, bx[o + 8])
                if depth then
                    -- a slippery block is slippery to a hull too (0.6, most blocks: the hull's own friction)
                    local slip = bx[o + 7]
                    local f = slip > 0.61 and fr * max(0.05, (1 - slip) / 0.4) or fr
                    add_contacts(self, A, B, depth, nx, ny, nz, 0, f, hull.restitution or re0)
                end
            end
        end
    end
    if self.nc > 0 then solve(self, iterations or 6) end
    return self.nc, -self.impact
end

-- the hulls against another body's: both are moved; returns the contacts and the hardest impact
function Body:collide_body(other, iterations)
    self.nc, self.impact = 0, 0
    OTHER[1] = other
    local A, B = self.other, self.obb
    for i = 1, #other.hulls do
        for h = 1, #self.hulls do
            obb_of_hull(other, other.hulls[i], A)
            obb_of_hull(self, self.hulls[h], B)
            local depth, nx, ny, nz = sat(A, B, 0)
            if depth then add_contacts(self, A, B, depth, nx, ny, nz, 1, min(self.friction, other.friction), min(self.restitution, other.restitution)) end
        end
    end
    if self.nc > 0 then
        solve(self, iterations or 6)
        other:update()
    end
    OTHER[1] = nil
    return self.nc, -self.impact
end

-- the entities in the way (players, mobs, item-less vehicles: sc.world.entity_boxes, not except_id nor what rides
-- the body): each one the hulls meet is pushed away and pushes back, as a body of mass (fn(kind) or 80 kg) would;
-- hit(id, kind, speed) is called for each one met closing faster than 1 m/s. Returns how many were met.
local EB = {kind = {}}
function Body:collide_entities(except_id, hit, mass_of, dim)
    local x0, y0, z0, x1, y1, z1 = self:bounds(nil, 0.3)
    local n = world.entity_boxes(x0, y0, z0, x1, y1, z1, EB, except_id, dim or self.dim)
    if n == 0 then return 0 end
    local A, B = self.other, self.obb
    local met = 0
    for i = 0, n - 1 do
        local o = i * 10
        local kind = EB.kind[i + 1]
        if kind ~= "body" then
            obb_of_box(EB[o + 2], EB[o + 3], EB[o + 4], EB[o + 5], EB[o + 6], EB[o + 7], A)
            for h = 1, #self.hulls do
                obb_of_hull(self, self.hulls[h], B)
                -- the entity against the hull, in the hull's frame: pushed out along the hull's side or its end,
                -- whichever it is less deep past (a body runs into what stands about, it does not press it into
                -- the ground)
                local cx, cy, cz = A[1] - B[1], A[2] - B[2], A[3] - B[3]
                local lx, ly, lz = cx * B[4] + cy * B[5] + cz * B[6], cx * B[7] + cy * B[8] + cz * B[9], cx * B[10] + cy * B[11] + cz * B[12]
                local ox = B[13] + radius(A, B[4], B[5], B[6]) - abs(lx)
                local oy = B[14] + radius(A, B[7], B[8], B[9]) - abs(ly)
                local oz = B[15] + radius(A, B[10], B[11], B[12]) - abs(lz)
                local depth, nx, ny, nz
                if ox > 0.01 and oy > 0.01 and oz > 0.01 then
                    if ox < oz then
                        local sg = lx < 0 and -1 or 1
                        depth, nx, ny, nz = ox, B[4] * sg, B[5] * sg, B[6] * sg
                    else
                        local sg = lz < 0 and -1 or 1
                        depth, nx, ny, nz = oz, B[10] * sg, B[11] * sg, B[12] * sg
                    end
                end
                if depth then
                    local m = mass_of and mass_of(kind, EB[o + 1]) or 80
                    local r = radius(A, nx, ny, nz)
                    local px, py, pz = A[1] - nx * r, A[2] - ny * r, A[3] - nz * r
                    local vx, vy, vz = self:velocity_at(px, py, pz)
                    local ux, uy, uz = EB[o + 8], EB[o + 9], EB[o + 10]
                    local vn = (ux - vx) * nx + (uy - vy) * ny + (uz - vz) * nz
                    local j = 0
                    if vn < 0 then
                        j = -(1 + 0.3) * vn / (1 / m + self:mass_along(nx, ny, nz, px, py, pz))
                        self:impulse(-nx * j, -ny * j, -nz * j, px, py, pz)
                    end
                    -- the entity: the bounce, and out of the hull (a step of at most 4 m/s)
                    local out = min(depth * 20, 4)
                    local dv = j / m + out
                    local up = (abs(ny) < 0.7 and -vn > 3) and min(-vn * 0.15, 3) or 0
                    sc.entities.push(EB[o + 1], nx * dv, ny * dv + up, nz * dv, dim or self.dim)
                    if hit and -vn > 1 then hit(EB[o + 1], kind, -vn) end
                    met = met + 1
                    break
                end
            end
        end
    end
    return met
end

-- the bodies of sc.bodies near this one (sc.world.entity_boxes' "body" kind): their ids, into out; returns how many
function Body:nearby_bodies(except_id, out, dim)
    local x0, y0, z0, x1, y1, z1 = self:bounds(nil, 0.5)
    local n = world.entity_boxes(x0, y0, z0, x1, y1, z1, EB, except_id, dim or self.dim)
    local k = 0
    for i = 0, n - 1 do
        if EB.kind[i + 1] == "body" then k = k + 1; out[k] = EB[i * 10 + 1] end
    end
    for i = k + 1, #out do out[i] = nil end
    return k
end

-- Archimedes and drag over sample points {{x, y, z, volume}, ...} (body coordinates, m^3 each): the buoyant force
-- of the liquid each point is under (WATER kg/m^3, or LAVA), at the point; and a drag of drag * the point's
-- velocity * its share. Returns the submerged volume (m^3) and the liquid kind (1 water, 2 lava, 0 none) of the most.
function Body:buoyancy(points, drag, density)
    if self.nl == 0 then return 0, 0 end
    local sub, kinds, g = 0, 0, self.gravity
    drag = drag or 0
    for i = 1, #points do
        local p = points[i]
        local px, py, pz = self:point(p[1], p[2], p[3])
        local depth, kind = self:liquid_at(px, py, pz)
        if depth > 0 then
            -- a point is a cube of its volume: how much of it is under the surface
            local side = p[4] ^ (1 / 3)
            local frac = min(1, (depth + side * 0.5) / side)
            local v = p[4] * frac
            local rho = density or (kind == 2 and P.LAVA or P.WATER)
            self:force(0, rho * g * v, 0, px, py, pz)
            if drag > 0 then
                local vx, vy, vz = self:velocity_at(px, py, pz)
                local k = drag * frac
                self:force(-vx * k, -vy * k, -vz * k, px, py, pz)
            end
            sub = sub + v
            kinds = max(kinds, kind)
        end
    end
    return sub, kinds
end

return P
