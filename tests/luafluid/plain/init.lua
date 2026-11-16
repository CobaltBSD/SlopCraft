-- tests/luafluid/plain: a mod with no fluid, which still reaches sc.fluids - nothing of the fluid system may be
-- installed for it (tests/test_luafluid.c checks the engine's hooks).
assert(sc.fluids.get("water") == sc.fluids.WATER and sc.fluids.stack("lava", 1000).amount == 1000, "the registry is there")
assert(sc.fluids.util.get_fluid_contained("minecraft:lava_bucket").fluid == sc.fluids.LAVA, "and FluidUtil")
