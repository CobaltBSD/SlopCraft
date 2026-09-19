/* blocks_all.c - calls every block family registration function. */
#include "blocks_internal.h"

int g_leaves_fancy = 1;

void blocks_register_all(void) {
    blocks_register_terrain();
    blocks_register_liquids();
    blocks_register_plants();
    blocks_register_shapes();
    blocks_register_redstone();
    blocks_register_containers();
}
