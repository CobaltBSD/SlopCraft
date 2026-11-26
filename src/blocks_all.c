/* blocks_all.c - calls every block family registration function. */
#include "blocks_internal.h"

int g_leaves_fancy = 1;
int g_leaves_lite_any;
SC_THREAD_LOCAL int t_leaves_lite;

void blocks_register_all(void) {
    blocks_register_terrain();
    blocks_register_liquids();
    blocks_register_plants();
    blocks_register_shapes();
    blocks_register_redstone();
    blocks_register_containers();
}
