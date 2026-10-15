-- Coppermagic: Forge's registries past blocks and items, from Lua - a potion with its potion types and brewing, an
-- enchantment, a biome in the overworld and in a dimension of its own, a villager profession with its trades, a
-- sound event, advancements with a trigger of the mod's own, and a configuration file of the mod's choosing.
--
-- Each registration is what a Forge mod writes in its RegistryEvent.Register handlers, and each function in a
-- definition is a method a Forge mod overrides (Potion.performEffect, Enchantment.calcDamageByCreature,
-- Biome.decorate, an ITradeList, an ICriterionTrigger's test). Chapter 19 of the manual lists every field.

-- ---------------------------------------------------------------- configuration
-- Forge's Configuration over a file of the mod's own under config/ - here config/coppermagic/coppermagic.cfg, which
-- the game writes with every setting, its comment and its default the first time it starts.

local cfg = sc.config.open("coppermagic/coppermagic.cfg")
local GROVE_WEIGHT = cfg:get_int("worldgen", "groveWeight", 10, 0, 100, "How often the copper grove is picked among the warm biomes")
local SIGHT_SECONDS = cfg:get_int("potions", "galvanizedSeconds", 180, 1, 3600, "How long a potion of galvanization lasts")
local TRADES = cfg:get_bool("villagers", "coppersmithTrades", true, "Whether the coppersmith sells anything")
cfg:comment("worldgen", "Where the copper grove grows")
if cfg:has_changed() then cfg:save() end

-- ---------------------------------------------------------------- a potion, its types and its brewing
-- Potion: a colour, an icon of the mod's own (assets/textures/gui/effects.png, 18x18), an attribute modifier while it
-- lasts (+25% knockback resistance per level), and performEffect every 40 ticks (isReady): a heart back.

local GALVANIZED = sc.potions.register {
    name         = "galvanized",
    display_name = "Galvanized",
    color        = 0xD8803A,
    beneficial   = true,
    icon         = "gui/effects", icon_size = 18,
    attributes   = {
        { attribute = "generic.knockbackResistance", uuid = "6f2b1d6e-3c5a-4c1e-9a7d-2f5b8e1c0a11", amount = 0.25, operation = 0 },
    },
    ready        = function(duration, amplifier) return duration % math.max(1, 40 / (amplifier + 1)) == 0 end,
    perform      = function(entity, amplifier) sc.entities.heal(entity.id, 1) end,
}

sc.potions.type { name = "galvanized", display_name = "Galvanization", effects = {{ GALVANIZED, SIGHT_SECONDS * 20, 0 }} }
sc.potions.type { name = "long_galvanized", base = "galvanized", effects = {{ GALVANIZED, SIGHT_SECONDS * 20 * 8 / 3, 0 }} }
sc.potions.type { name = "strong_galvanized", base = "galvanized", effects = {{ GALVANIZED, SIGHT_SECONDS * 10, 1 }} }

-- PotionHelper.addMix: awkward + an iron nugget, then redstone and glowstone as vanilla's own potions take them
sc.brewing.mix("minecraft:awkward", "minecraft:iron_nugget", "coppermagic:galvanized")
sc.brewing.mix("coppermagic:galvanized", "minecraft:redstone", "coppermagic:long_galvanized")
sc.brewing.mix("coppermagic:galvanized", "minecraft:glowstone_dust", "coppermagic:strong_galvanized")
-- BrewingRecipeRegistry.addRecipe: a water bottle and lapis make a bottle o' enchanting
sc.brewing.recipe { input = "minecraft:potion", ingredient = "minecraft:dye@4", output = "minecraft:experience_bottle" }

-- ---------------------------------------------------------------- an enchantment
-- A weapon enchantment: rare, three levels, not with Sharpness; calcDamageByCreature adds 1.5 a level (3 against the
-- undead), onEntityDamaged slows what it hits.

sc.enchantments.register {
    name               = "conductive",
    display_name       = "Conductive",
    rarity             = "rare",
    type               = "weapon",
    max_level          = 3,
    min_enchantability = { base = 12, per_level = 11 },
    incompatible       = { "minecraft:sharpness" },
    damage_bonus       = function(level, creature) return level * (creature == "undead" and 3.0 or 1.5) end,
    on_entity_damaged  = function(user, target, level)
        if target.health then sc.entities.effect(target.id, "minecraft:slowness", level * 2, 0) end
    end,
}

-- ---------------------------------------------------------------- a biome
-- A birch forest's class with its own climate, colours and decorator, in the overworld's warm list
-- (BiomeManager.addBiome), where villages may stand and the world may start, with cows and rabbits of its own and a
-- decorate() that lays a few hardened clay patches with the decorator's own Random.

GROVE = sc.biomes.register {
    name             = "copper_grove",
    display_name     = "Copper Grove",
    base             = "birch_forest",
    temperature      = 0.8,
    rainfall         = 0.5,
    base_height      = 0.15,
    height_variation = 0.15,
    grass_color      = 0xC89A50,
    foliage_color    = 0xD87A30,
    water_color      = 0xE0A060,
    decorator        = { trees = 6, flowers = 4, grass = 6 },
    generation       = {{ "warm", GROVE_WEIGHT }},
    village          = true,
    spawn_biome      = true,
    types            = { "FOREST", "MAGICAL" },
    spawns           = { creature = {{ "minecraft:cow", 8, 2, 4 }, { "minecraft:rabbit", 6, 2, 3 }} },
    tree             = function(random) return random:next_int(4) == 0 and "big_oak" or "birch" end,
    decorate         = function(ctx)
        if ctx.random:next_int(3) ~= 0 then return end
        local x, z = ctx.x + 8 + ctx.random:next_int(16), ctx.z + 8 + ctx.random:next_int(16)
        local y = sc.world.height(x, z) - 1
        if sc.world.get_block(x, y, z) == "minecraft:grass" then sc.world.set_block(x, y, z, "minecraft:hardened_clay") end
    end,
}

-- a dimension that is nothing but the grove (BiomeProviderSingle over the overworld's generator)
GROVE_DIM = sc.dimensions.register {
    name         = "copper_grove",
    display_name = "The Copper Grove",
    generator    = "overworld",
    biome        = GROVE,
    respawn_here = false,
}

-- EntityRegistry.addSpawn on vanilla's biomes too
sc.biomes.add_spawn({ "minecraft:forest", "minecraft:birch_forest" }, "creature", "minecraft:rabbit", 3, 2, 3)

-- ---------------------------------------------------------------- a villager profession
-- VillagerProfession with its skins (assets/textures/entity/villager/coppersmith.png) and one career whose levels
-- trade with vanilla's own ITradeList shapes, and one of the mod's own (a function given the villager's Random).

if TRADES then
    sc.villagers.profession {
        name        = "coppersmith",
        skin        = "entity/villager/coppersmith",
        zombie_skin = "entity/zombie_villager/coppersmith",
        careers     = {{
            name = "coppersmith", display_name = "Coppersmith",
            trades = {
                [1] = {
                    { emerald_for = "minecraft:iron_nugget", price = { 18, 24 } },
                    function(villager, random)
                        return {{ buy = "minecraft:emerald#" .. (2 + random:next_int(3)),
                                  sell = { item = "minecraft:potion", potion = "coppermagic:galvanized" } }}
                    end,
                },
                [2] = {
                    { enchanted = "minecraft:iron_sword", price = { 6, 9 } },
                    { buy = "minecraft:iron_ingot", buy_count = { 4, 6 }, sell = "minecraft:golden_apple", sell_count = { 1, 1 } },
                },
            },
        }},
    }
end

-- VillagerCareer.addTrade on one of vanilla's careers: the cleric sells redstone for nuggets
sc.villagers.trade("minecraft:priest", "cleric", 2, { sell = "minecraft:iron_nugget", price = { -8, -6 } })

-- ---------------------------------------------------------------- a sound event
-- SoundEvent coppermagic:zap, which assets/sounds.json names: the subtitle and assets/sounds/zap.ogg

ZAP = sc.sounds.register("zap")

-- ---------------------------------------------------------------- advancements
-- assets/advancements/*.json, loaded as ForgeHooks.loadAdvancements loads a mod's: root.json is granted by the
-- mod's own trigger, fired below when a player becomes galvanized; grove.json by vanilla's location trigger in the
-- mod's biome; never.json's conditions name a mod that is not installed, so it is left out.

sc.advancements.trigger {
    name = "galvanized",
    test = function(conditions, data, player) return data.amplifier >= (conditions.amplifier or 0) end,
}

sc.on("potion_added", function(e)
    if e.effect == GALVANIZED and e.player and not e.remote then
        sc.advancements.fire(e.player, "galvanized", { amplifier = e.amplifier })
        sc.world.play_sound(ZAP, e.entity.x, e.entity.y, e.entity.z, 1.0, 1.0)
    end
end)

sc.on("advancement", function(e)
    if e.advancement == "coppermagic:grove" then sc.log(e.player .. " found the copper grove") end
end)

-- ---------------------------------------------------------------- commands for trying it out
sc.commands.register {
    name = "grove", usage = "/grove", permission = 2,
    run = function(ctx)
        if not ctx.player then return false end
        sc.players.teleport(ctx.player, 8.5, 90, 8.5, GROVE_DIM)
    end,
}

sc.commands.register {
    name = "zap", usage = "/zap", permission = 0,
    run = function(ctx)
        sc.world.play_sound(ZAP, ctx.x, ctx.y, ctx.z, 1.0, 1.0)
        return "zap!"
    end,
}
