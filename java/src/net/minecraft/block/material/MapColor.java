/* Minecraft 1.12.2 API, written from scratch for SlopCraft (the vanilla palette ids and colours). */
package net.minecraft.block.material;

import net.minecraft.item.EnumDyeColor;

public class MapColor {
    public static final MapColor[] COLORS = new MapColor[64];
    public static final MapColor[] BLOCK_COLORS = new MapColor[16];
    public static final MapColor AIR = new MapColor(0, 0), GRASS = new MapColor(1, 8368696), SAND = new MapColor(2, 16247203),
        CLOTH = new MapColor(3, 0xC7C7C7), TNT = new MapColor(4, 0xFF0000), ICE = new MapColor(5, 0xA0A0FF), IRON = new MapColor(6, 0xA7A7A7),
        FOLIAGE = new MapColor(7, 31744), SNOW = new MapColor(8, 0xFFFFFF), CLAY = new MapColor(9, 10791096), DIRT = new MapColor(10, 9923917),
        STONE = new MapColor(11, 0x707070), WATER = new MapColor(12, 0x4040FF), WOOD = new MapColor(13, 9402184), QUARTZ = new MapColor(14, 0xFFFCF5),
        ADOBE = new MapColor(15, 14188339), MAGENTA = new MapColor(16, 11685080), LIGHT_BLUE = new MapColor(17, 6724056),
        YELLOW = new MapColor(18, 0xE5E533), LIME = new MapColor(19, 8375321), PINK = new MapColor(20, 15892389), GRAY = new MapColor(21, 0x4C4C4C),
        SILVER = new MapColor(22, 0x999999), CYAN = new MapColor(23, 5013401), PURPLE = new MapColor(24, 8339378), BLUE = new MapColor(25, 3361970),
        BROWN = new MapColor(26, 6704179), GREEN = new MapColor(27, 6717235), RED = new MapColor(28, 0x993333), BLACK = new MapColor(29, 0x191919),
        GOLD = new MapColor(30, 16445005), DIAMOND = new MapColor(31, 6085589), LAPIS = new MapColor(32, 4882687), EMERALD = new MapColor(33, 55610),
        OBSIDIAN = new MapColor(34, 8476209), NETHERRACK = new MapColor(35, 0x700200),
        WHITE_STAINED_HARDENED_CLAY = new MapColor(36, 13742497), ORANGE_STAINED_HARDENED_CLAY = new MapColor(37, 10441252),
        MAGENTA_STAINED_HARDENED_CLAY = new MapColor(38, 9787244), LIGHT_BLUE_STAINED_HARDENED_CLAY = new MapColor(39, 7367818),
        YELLOW_STAINED_HARDENED_CLAY = new MapColor(40, 12223780), LIME_STAINED_HARDENED_CLAY = new MapColor(41, 6780213),
        PINK_STAINED_HARDENED_CLAY = new MapColor(42, 10505550), GRAY_STAINED_HARDENED_CLAY = new MapColor(43, 0x392923),
        SILVER_STAINED_HARDENED_CLAY = new MapColor(44, 8874850), CYAN_STAINED_HARDENED_CLAY = new MapColor(45, 0x575C5C),
        PURPLE_STAINED_HARDENED_CLAY = new MapColor(46, 8014168), BLUE_STAINED_HARDENED_CLAY = new MapColor(47, 4996700),
        BROWN_STAINED_HARDENED_CLAY = new MapColor(48, 4993571), GREEN_STAINED_HARDENED_CLAY = new MapColor(49, 5001770),
        RED_STAINED_HARDENED_CLAY = new MapColor(50, 9321518), BLACK_STAINED_HARDENED_CLAY = new MapColor(51, 2430480);
    public final int colorValue;
    public final int colorIndex;
    private MapColor(int index, int color) {
        if (index < 0 || index > 63) throw new IndexOutOfBoundsException("Map colour ID must be between 0 and 63 (inclusive)");
        colorIndex = index;
        colorValue = color;
        COLORS[index] = this;
    }
    public int getMapColor(int shade) {
        int s = shade == 3 ? 135 : shade == 2 ? 255 : shade == 0 ? 180 : 220;
        int r = (colorValue >> 16 & 255) * s / 255, g = (colorValue >> 8 & 255) * s / 255, b = (colorValue & 255) * s / 255;
        return -16777216 | r << 16 | g << 8 | b;
    }
    public static MapColor getBlockColor(EnumDyeColor dye) { return BLOCK_COLORS[dye.getMetadata()]; }
    static {
        MapColor[] dyes = {SNOW, ADOBE, MAGENTA, LIGHT_BLUE, YELLOW, LIME, PINK, GRAY, SILVER, CYAN, PURPLE, BLUE, BROWN, GREEN, RED, BLACK};
        System.arraycopy(dyes, 0, BLOCK_COLORS, 0, 16);
    }
}
