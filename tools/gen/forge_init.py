#!/usr/bin/env python3
"""Generates the net.minecraft.init constant classes of the Forge shim (java/src/net/minecraft/init/*.java) and the
vanilla wrapper factory slopcraft/forge/VanillaTypes.java from the field lists of tools/src-mcp/net/minecraft/init.
Only names are taken from the decompiled source (field name, declared type, registry name) - the API surface a mod
links against; the generated code is our own. Classes named as field types that the shim does not hand-write get a
small generated stub (marked "Generated stub", regenerated each run; a hand-written file is never touched).

Run from the project root: python tools/gen/forge_init.py"""
import os, re

SRC = os.path.join("tools", "src-mcp", "net", "minecraft", "init")
OUT = os.path.join("java", "src")
STUB_MARK = "/* Generated stub (tools/gen/forge_init.py)"

# init class -> (registrar method, value package for unqualified types)
INITS = {
    "Blocks": ("block", "net.minecraft.block"),
    "Items": ("item", "net.minecraft.item"),
    "SoundEvents": ("sound", "net.minecraft.util"),
    "MobEffects": ("potion", "net.minecraft.potion"),
    "Enchantments": ("enchantment", "net.minecraft.enchantment"),
    "Biomes": ("biome", "net.minecraft.world.biome"),
    "PotionTypes": ("potionType", "net.minecraft.potion"),
}
BASE = {"Block": "net.minecraft.block.Block", "Item": "net.minecraft.item.Item", "SoundEvent": "net.minecraft.util.SoundEvent",
        "Potion": "net.minecraft.potion.Potion", "Enchantment": "net.minecraft.enchantment.Enchantment",
        "Biome": "net.minecraft.world.biome.Biome", "PotionType": "net.minecraft.potion.PotionType"}
# superclass and constructor call of generated stubs
BLOCK_STUBS = {
    "BlockGrass": ("Block", "super(Material.GRASS);"), "BlockLeaves": ("Block", "super(Material.LEAVES);"),
    "BlockSand": ("BlockFalling", "super(Material.SAND);"), "BlockFlower": ("BlockBush", "super(Material.PLANTS);"),
    "BlockBush": None, "BlockTallGrass": ("BlockBush", "super(Material.VINE);"), "BlockDeadBush": ("BlockBush", "super(Material.VINE);"),
    "BlockPistonBase": ("BlockDirectional", "super(Material.PISTON);"), "BlockPistonExtension": ("BlockDirectional", "super(Material.PISTON);"),
    "BlockPistonMoving": ("BlockContainer", "super(Material.PISTON);"), "BlockFire": ("Block", "super(Material.FIRE);"),
    "BlockRedstoneWire": ("Block", "super(Material.CIRCUITS);"), "BlockChest": ("BlockContainer", "super(Material.WOOD);"),
    "BlockCactus": ("Block", "super(Material.CACTUS);"), "BlockReed": ("Block", "super(Material.PLANTS);"),
    "BlockPortal": ("BlockBreakable", "super(Material.PORTAL, false);"), "BlockRedstoneRepeater": ("BlockRedstoneDiode", "super(false);"),
    "BlockTripWireHook": ("Block", "super(Material.CIRCUITS);"), "BlockBeacon": ("BlockContainer", "super(Material.GLASS);"),
    "BlockSkull": ("BlockContainer", "super(Material.CIRCUITS);"), "BlockHopper": ("BlockContainer", "super(Material.IRON);"),
    "BlockRedstoneComparator": ("BlockRedstoneDiode", "super(false);"), "BlockDaylightDetector": ("BlockContainer", "super(Material.WOOD);"),
    "BlockSlab": ("Block", "super(Material.ROCK);"), "BlockDoublePlant": ("BlockBush", "super(Material.VINE);"),
    "BlockStainedGlass": ("BlockBreakable", "super(Material.GLASS, false);"), "BlockStainedGlassPane": ("BlockPane", "super(Material.GLASS, false);"),
    "BlockMycelium": ("Block", "super(Material.GRASS);"), "BlockCauldron": ("Block", "super(Material.IRON);"),
    "BlockDoor": ("Block", "super(Material.WOOD);"), "BlockLiquid": ("Block", "super(Material.WATER);"),
    "BlockDynamicLiquid": ("BlockLiquid", "super(Material.WATER);"), "BlockStaticLiquid": ("BlockLiquid", "super(Material.WATER);"),
    "BlockShulkerBox": ("BlockContainer", "super(Material.ROCK);"), "BlockTrapDoor": ("Block", "super(Material.WOOD);"),
    "BlockFence": ("Block", "super(Material.WOOD, MapColor.WOOD);"), "BlockFarmland": ("Block", "super(Material.GROUND);"),
    "BlockRedstoneDiode": ("BlockHorizontal", "super(Material.CIRCUITS);"), "BlockBreakable": ("Block", "super(Material.GLASS);"),
    "BlockPane": ("Block", "super(Material.GLASS);"),
}
# stubs whose constructor takes arguments (the factory passes these)
STUB_CTOR_PARAMS = {"BlockBreakable": "Material m, boolean ignoreSimilarity", "BlockPane": "Material m, boolean canDrop",
                    "BlockRedstoneDiode": "boolean powered"}
STUB_CTOR_BODY = {"BlockBreakable": "super(m);", "BlockPane": "super(m);", "BlockRedstoneDiode": "super(Material.CIRCUITS);"}
# factory expressions for wrapper instances by declared type
FACTORY = {
    "Block": "new Block(net.minecraft.block.material.Material.ROCK)",
    "BlockPortal": "new BlockPortal()", "BlockStainedGlass": "new BlockStainedGlass()",
    "BlockStainedGlassPane": "new BlockStainedGlassPane()", "BlockRedstoneRepeater": "new BlockRedstoneRepeater()",
    "BlockRedstoneComparator": "new BlockRedstoneComparator()",
    "Item": "new Item()", "ItemArmor": "new ItemArmor(ItemArmor.ArmorMaterial.LEATHER, 0, net.minecraft.inventory.EntityEquipmentSlot.HEAD)",
    "ItemPotion": "new ItemPotion()", "ItemShears": "new ItemShears()", "ItemMap": "new ItemMap()", "ItemFishingRod": "new ItemFishingRod()",
    "ItemEmptyMap": "new ItemEmptyMap()", "ItemBow": "new ItemBow()", "ItemArmorStand": "new ItemArmorStand()",
}
ITEM_STUBS = {
    "ItemPotion": ("Item", ""), "ItemShears": ("Item", ""), "ItemMap": ("Item", ""), "ItemFishingRod": ("Item", ""),
    "ItemEmptyMap": ("Item", ""), "ItemBow": ("Item", ""), "ItemArmorStand": ("Item", ""),
}


def parse(cls):
    txt = open(os.path.join(SRC, cls + ".java"), encoding="utf-8").read()
    decls = re.findall(r"public static final ([A-Za-z.]+) ([A-Z_0-9]+)\s*[;=]", txt)
    names = {}
    for m in re.finditer(r"((?:[A-Z_0-9]+\s*=\s*)+)(?:\([A-Za-z.]+\))?\s*\w+\.getRegistered\w+\(\"([^\"]+)\"\)", txt):
        for n in re.findall(r"([A-Z_0-9]+)\s*=", m.group(1)):
            names[n] = m.group(2)
    return [(t, n, names.get(n)) for t, n in decls]


def write_if_generated(path, text):
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            if STUB_MARK not in f.read(300):
                return False
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return True


def main():
    factories = []
    for cls, (reg, pkg) in INITS.items():
        fields = parse(cls)
        out = ["/* Generated by tools/gen/forge_init.py from the field list of vanilla %s: the constants look up the engine's\n" % cls,
               " * registries through slopcraft.forge.Registrar (written for SlopCraft, no vanilla code). */\n",
               "package net.minecraft.init;\n\n",
               "import net.minecraft.block.*;\nimport net.minecraft.item.*;\n" if cls in ("Blocks", "Items") else "",
               "\npublic class %s {\n" % cls]
        base = {"Blocks": "Block", "Items": "Item", "SoundEvents": "SoundEvent", "MobEffects": "Potion", "Enchantments": "Enchantment",
                "Biomes": "Biome", "PotionTypes": "PotionType"}[cls]
        for t, n, rn in fields:
            if rn is None:
                print("warning: no registry name for %s.%s" % (cls, n))
                continue
            ft = t if "." in t or cls in ("Blocks", "Items") else BASE[t] if t in BASE else t
            cast = "" if t == base else "(%s) " % ft
            out.append('    public static final %s %s = %sslopcraft.forge.Registrar.%s("%s");\n' % (ft, n, cast, reg, rn))
            if cls in ("Blocks", "Items"):
                factories.append((cls, rn, t))
        out.append("}\n")
        path = os.path.join(OUT, "net", "minecraft", "init", cls + ".java")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write("".join(out))
    # stubs
    made = 0
    for name, spec in list(BLOCK_STUBS.items()) + [(k, v) for k, v in ITEM_STUBS.items()]:
        if spec is None:
            continue
        sup, ctor = spec
        pkg = "net.minecraft.item" if name.startswith("Item") else "net.minecraft.block"
        params = STUB_CTOR_PARAMS.get(name, "")
        body = STUB_CTOR_BODY.get(name, ctor)
        text = ("%s: a vanilla block/item class that mods reference by type; it behaves like its superclass. */\n"
                "package %s;\n\nimport net.minecraft.block.material.*;\n\npublic class %s extends %s {\n    public %s(%s) { %s }\n}\n"
                % (STUB_MARK, pkg, name, sup, name, params, body))
        if name in ("BlockPortal", "BlockStainedGlass", "BlockStainedGlassPane", "BlockRedstoneRepeater", "BlockRedstoneComparator"):
            text = text.replace("    public %s() { %s }\n" % (name, body), "    public %s() { %s }\n" % (name, ctor))
        if write_if_generated(os.path.join(OUT, *pkg.split("."), name + ".java"), text):
            made += 1
    # factory
    out = ["/* Generated by tools/gen/forge_init.py: registry name -> wrapper class for the engine's vanilla blocks and items\n",
           " * (the class each is declared as in vanilla's Blocks / Items, so the constants have the declared types). */\n",
           "package slopcraft.forge;\n\nimport net.minecraft.block.*;\nimport net.minecraft.item.*;\n\n",
           "final class VanillaTypes {\n    private VanillaTypes() {}\n",
           "    static Block block(String name) {\n        switch (name) {\n"]
    for cls, rn, t in factories:
        if cls == "Blocks" and t != "Block":
            out.append('            case "%s": return %s;\n' % (rn, FACTORY.get(t, "new %s()" % t)))
    out.append("            default: return new Block(net.minecraft.block.material.Material.ROCK);\n        }\n    }\n")
    out.append("    static Item item(String name) {\n        switch (name) {\n")
    for cls, rn, t in factories:
        if cls == "Items" and t != "Item":
            out.append('            case "%s": return %s;\n' % (rn, FACTORY.get(t, "new %s()" % t)))
    out.append("            default: return new Item();\n        }\n    }\n}\n")
    with open(os.path.join(OUT, "slopcraft", "forge", "VanillaTypes.java"), "w", encoding="utf-8", newline="\n") as f:
        f.write("".join(out))
    print("forge_init: %d stubs written" % made)


if __name__ == "__main__":
    main()
