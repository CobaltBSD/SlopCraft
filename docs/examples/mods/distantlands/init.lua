-- Distant Lands: a level-of-detail horizon far past the loaded chunks.
--
-- What it uses is sc.lod (docs/manual ch. 19, "How far the client sees"):
--
--   sc.lod.enable{distance = blocks, detail = 1..4, generator = true, saves = true}
--                         the horizon on: terrain out to `distance` blocks (256..16384) in tiles of 128 blocks,
--                         each a grid of cells 1, 2, 4, 8, 16 or 32 blocks wide - 1 block next to the loaded chunks,
--                         coarser away from them, ring k 48 * detail * 2^k blocks deep. A cell is a block of one height
--                         and one colour, from the chunks the client holds, then the save's region files (single
--                         player), then the world generator's height and biome at the cell's centre (single player:
--                         nothing is generated or written). Drawn behind the loaded chunks and under one fog with
--                         them; day and night reach it through the same lightmap.
--   sc.lod.set{...}       the same settings, on or off as they are
--   sc.lod.disable()      the horizon off, its memory given back
--   sc.lod.sampler(fn)    a source of the mod's own for land nothing has generated, in place of the generator:
--                         fn(x, z, cell) -> height[, 0xRRGGBB] for the column at (x, z) of a cell `cell` blocks wide,
--                         or nil to leave the cell empty; asked on the client's thread, a few milliseconds a frame
--   sc.lod.stats()        tiles, cells drawn, memory, where the samples came from
--
-- On a server (no seed, no save) the horizon has only what the client has been sent: the generator and the region
-- files are single player's. The config's "distance" (2048) and "detail" (2) pick the horizon; "flat_sampler" true
-- replaces the generator with the sampler below, an example of a mod's own: a calm sea level with gentle hills.

local distance = sc.config.get("distance", 2048)
local detail = sc.config.get("detail", 2)

if sc.config.get("flat_sampler", false) then
    sc.lod.sampler(function(x, z, cell)
        local h = 64 + math.floor(6 * math.sin(x / 97) + 5 * math.cos(z / 131))
        if h <= 63 then return 63, 0x3F76E4 end          -- the sea, in vanilla's water colour
        return h, h > 67 and 0x7FB238 or 0xDBCFA3         -- grass on the hills, sand on the shore
    end)
end

local s = sc.lod.enable { distance = distance, detail = detail }
sc.log(("horizon out to %d blocks, detail %d"):format(s.distance, s.detail))

-- /distantlands [distance]: the horizon's figures, or its distance set
sc.commands.register {
    name = "distantlands", client = true,
    usage = "/distantlands [distance|off|on]",
    run = function(ctx)
        local a = ctx.args[1]
        if a == "off" then sc.lod.disable() return "horizon off" end
        if a == "on" then sc.lod.enable() return "horizon on" end
        local n = tonumber(a or "")
        if n then return ("horizon out to %d blocks"):format(sc.lod.set { distance = n }.distance) end
        local st = sc.lod.stats()
        return ("horizon: %d tiles (%d meshed, %d pending), %d cells drawn, %.1f MB on the GPU, %.1f MB on the CPU; " ..
                "samples: %d chunks from the client, %d from the save, %d from the generator, %d from a sampler"):format(
                st.tiles, st.meshed, st.pending, st.cells_drawn, st.gpu_bytes / 1048576, st.cpu_bytes / 1048576,
                st.from_client, st.from_saves, st.from_generator, st.from_sampler)
    end,
}
