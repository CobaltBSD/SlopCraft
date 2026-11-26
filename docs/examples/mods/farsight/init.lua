-- Farsight: render distances up to 128 chunks.
--
-- What it uses is sc.view (docs/manual ch. 19, "How far the client sees"):
--
--   sc.view.set_max_distance(n)   the render distance's maximum - vanilla's 32 - raised to n (at most sc.view.LIMIT,
--                                 128). The Video Settings slider, F3+F and options.txt's renderDistance then go up
--                                 to n, and so does the view distance the integrated server sends the client.
--   sc.view.set_simulation_distance(n)
--                                 how far from a player the integrated server holds and ticks chunks (3..32, 32
--                                 unless a mod says): past it the view's chunks are generated or read, sent and let
--                                 go again, so a 128-chunk view does not tick 66 000 chunks
--   sc.view.set_distance(n)       the distance itself, as the slider sets it (not saved)
--   sc.view.stats()               the far ring's figures
--
-- The engine does the rest: past 32 chunks the renderer walks the far ring over several frames instead of every
-- frame, draws it in a pass of its own with the depth precision a horizon 2048 blocks away needs, grows its tables
-- with the distance and frees what leaves it. A remote server - vanilla or SlopCraft - still decides its own view
-- distance (server.properties' view-distance, at most 32 on a vanilla server): the slider goes up to 128 there too,
-- but the client only gets what the server sends.
--
-- Memory: a chunk the client holds is about 64 KB, and the renderer's column for it about 10 KB, so 128 chunks
-- (257 x 257 chunks) is some 5 GB on the client before a single mesh. The config's "max_distance" picks the maximum
-- (64 is a quarter of that), "distance" the distance to start at (0: what options.txt says).

local max = sc.config.get("max_distance", 128)
local start = sc.config.get("distance", 0)
local sim = sc.config.get("simulation_distance", 32)
local detail = sc.config.get("far_detail", "reduced")

sc.view.set_max_distance(max)
sc.view.set_simulation_distance(sim)
sc.view.set_far_detail(detail)
if start > 0 then sc.view.set_distance(start) end
sc.log(("render distance up to %d chunks (now %d), simulation distance %d, %s detail past 32"):format(
    sc.view.max_distance(), sc.view.distance(), sc.view.simulation_distance(), sc.view.far_detail()))

-- /farsight [n]: the far ring's figures, or the render distance set to n
sc.commands.register {
    name = "farsight", client = true,
    usage = "/farsight [distance]",
    run = function(ctx)
        local n = tonumber(ctx.args[1] or "")
        if n then
            return ("render distance %d of %d"):format(sc.view.set_distance(n), sc.view.max_distance())
        end
        local s = sc.view.stats()
        return ("render distance %d of %d (near walk %d): far ring %d columns, %d sections reached, %d drawn; " ..
                "last far walk %.1f ms over %d walks"):format(s.distance, s.max, s.near, s.far_columns,
                s.far_sections, s.far_drawn, s.far_walk_ms, s.far_walks)
    end,
}
