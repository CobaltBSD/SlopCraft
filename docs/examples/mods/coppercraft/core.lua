-- Coppercraft's coremod: run before any mod's entry point (mod.json "coremod"), with sc.core open.
--
-- sc.core.transform is the Lua form of FML's IClassTransformer: every mod's source passes through it as it loads,
-- and what it returns is what runs. This one only flips a marker in Coppercraft's own init.lua, which /coppercore
-- then reports - the smallest proof that the transformer ran on code that had not loaded yet.

sc.core.transform(function(modid, file, source)
    if modid ~= "coppercraft" then return source end
    return (source:gsub("local CORE_PATCHED = false  %-%- @coremod", "local CORE_PATCHED = true  -- @coremod", 1))
end)
