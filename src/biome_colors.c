/* biome_colors.c - adapters from world positions to biome colours (Biome.getGrassColorAtPos etc.). */
#include "world.h"
#include "assets.h"
#include <stdlib.h>

int  gen_biome_grass_color(int id, int x, int y, int z);
int  gen_biome_foliage_color(int id, int x, int y, int z);
int  gen_biome_water_color(int id);
void gen_biome_set_colormaps(const uint8_t *grass_rgba256, const uint8_t *foliage_rgba256);

int biome_grass_color(World *w, int x, int y, int z) { return gen_biome_grass_color(world_get_biome(w, x, z), x, y, z); }
int biome_foliage_color(World *w, int x, int y, int z) { return gen_biome_foliage_color(world_get_biome(w, x, z), x, y, z); }
int biome_water_color(World *w, int x, int y, int z) { (void)y; return gen_biome_water_color(world_get_biome(w, x, z)); }

void biome_colors_init(void) {
    int gw, gh, fw, fh;
    uint8_t *g = assets_load_png("minecraft", "textures/colormap/grass.png", &gw, &gh);
    uint8_t *f = assets_load_png("minecraft", "textures/colormap/foliage.png", &fw, &fh);
    if (g && f && gw == 256 && gh == 256 && fw == 256 && fh == 256) gen_biome_set_colormaps(g, f);
    free(g);
    free(f);
}
