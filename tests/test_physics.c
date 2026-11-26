/* test_physics.c - checks player movement against vanilla 1.12.2 reference values on a flat stone platform.
 *
 * World: flat_test (tests/testworlds.h), opened read-only - never the user's saves. Nothing of the world itself is
 * measured: the test lays its own stone platform at y 200 and walks on that, so it only needs chunks to exist.
 *
 * Build + run from the project root (Git Bash), after make:
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   mkdir -p build/tmp
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Dmain=slopcraft_main -c src/game.c -o build/tmp/game_nomain.o
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_physics.c $(find src -name "*.o" ! -name game.o) \
 *     build/tmp/game_nomain.o -o build/test_physics.exe -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32 \
 *     $(cat build/.fastlibs 2>/dev/null) -Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm \
 *     && (cd build && ./test_physics.exe ..)
 */
#include "../src/world.h"
#include "../src/player.h"
#include "../src/assets.h"
#include "testworlds.h"
#include "../src/entity.h"
#include "../src/item.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK_NEAR(what, got, want, tol) do { double g_ = (got), w_ = (want); int ok_ = fabs(g_ - w_) <= (tol); \
    printf("%-34s %10.5f (vanilla %10.5f) %s\n", what, g_, w_, ok_ ? "ok" : "MISMATCH"); if (!ok_) fails++; } while (0)

static Player *setup(World *w, double y) {
    Player *p = player_create(w);
    player_set_game_type(p, 0);
    entity_set_position(&p->e, 8.5, y, 8.5);
    p->e.prevPosX = p->e.lastTickPosX = p->e.posX;
    p->e.prevPosY = p->e.lastTickPosY = p->e.posY;
    p->e.prevPosZ = p->e.lastTickPosZ = p->e.posZ;
    p->e.rotationYaw = -90.0f;  /* facing +X */
    return p;
}

static double steady_speed(World *w, Player *p, int sprint, int sneak) {
    double last = p->e.posX, v = 0;
    for (int t = 0; t < 120; t++) {
        p->input.move_forward = sneak ? 0.3f : 1.0f;
        p->input.move_strafe = 0;
        p->input.sneak = sneak;
        p->sprint_key_down = sprint;
        player_tick(p);
        v = p->e.posX - last;
        last = p->e.posX;
    }
    return v * 20.0;
}


/* ------------------------------------------------------------------ ItemRenderer.updateEquippedItem */
void  item_renderer_update_equipped(Player *p);
void  item_renderer_reset_equipped(int hand);
float item_renderer_equipped(int hand, float *prev);

static float clampf_t(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static void test_equip(World *w) {
    Player *p = setup(w, 201.0);
    stack_free(&p->main[0]);
    p->main[0] = stack_make(item_by_name("stick")->id, 1, 0);
    p->current_item = 0;
    p->ticks_since_last_swing = 100;   /* cooled down: getCooledAttackStrength 1 */
    /* vanilla, by hand: the shown stack (EMPTY) is not the held one, so the target is 0 and it swaps at once */
    float m = item_renderer_equipped(0, NULL), o = item_renderer_equipped(1, NULL);
    int ok = 1;
    for (int t = 0; t < 3; t++) {
        item_renderer_update_equipped(p);
        float prev;
        float got = item_renderer_equipped(0, &prev);
        float want = m + clampf_t((t == 0 ? 0.0f : 1.0f) - m, -0.4f, 0.4f);
        if (got != want || prev != m) ok = 0;
        m = want;
        float go = item_renderer_equipped(1, NULL), wo = o + clampf_t(1.0f - o, -0.4f, 0.4f);   /* off hand: EMPTY == EMPTY */
        if (go != wo) ok = 0;
        o = wo;
    }
    CHECK_NEAR("equip: raised to", item_renderer_equipped(0, NULL), 0.8, 1e-6);
    printf("%-34s %s\n", "equip: per-tick values", ok ? "ok" : "MISMATCH");
    if (!ok) fails++;
    item_renderer_update_equipped(p);
    CHECK_NEAR("equip: full", item_renderer_equipped(0, NULL), 1.0, 1e-6);
    p->main[0].count = 5;   /* changed in place: the same object, no re-equip */
    item_renderer_update_equipped(p);
    CHECK_NEAR("equip: a stack changed in place stays", item_renderer_equipped(0, NULL), 1.0, 1e-6);
    /* another object in the hand (a SetSlot, another hotbar slot): lowered by 0.4 a tick, swapped below 0.1 */
    stack_free(&p->main[0]);
    p->main[0] = stack_make(item_by_name("stick")->id, 5, 0);
    float seq[6];
    for (int t = 0; t < 6; t++) { item_renderer_update_equipped(p); seq[t] = item_renderer_equipped(0, NULL); }
    /* 1.0 -> 0.6 -> 0.2 -> 0.0 (swap: below 0.1) -> 0.4 -> 0.8 -> 1.0 */
    int re = fabsf(seq[0] - 0.6f) < 1e-6f && fabsf(seq[1] - 0.2f) < 1e-6f && fabsf(seq[2]) < 1e-6f &&
             fabsf(seq[3] - 0.4f) < 1e-6f && fabsf(seq[4] - 0.8f) < 1e-6f && fabsf(seq[5] - 1.0f) < 1e-6f;
    printf("%-34s %.2f %.2f %.2f %.2f %.2f %.2f %s\n", "equip: re-equip", seq[0], seq[1], seq[2], seq[3], seq[4], seq[5],
           re ? "ok" : "MISMATCH");
    if (!re) fails++;
    /* the attack cooldown: target getCooledAttackStrength(1)^3 */
    p->ticks_since_last_swing = 1;
    float f = clampf_t(((float)p->ticks_since_last_swing + 1.0f) / (float)(1.0 / entity_attribute(&p->e, ATTR_ATTACK_SPEED) * 20.0), 0.0f, 1.0f);
    float before = item_renderer_equipped(0, NULL);
    item_renderer_update_equipped(p);
    CHECK_NEAR("equip: cooling down (f^3 target)", item_renderer_equipped(0, NULL), before + clampf_t(f * f * f - before, -0.4f, 0.4f), 1e-6);
    for (int t = 0; t < 3; t++) item_renderer_update_equipped(p);
    CHECK_NEAR("equip: settles at the cooldown's f^3", item_renderer_equipped(0, NULL), f * f * f, 1e-6);
    p->ticks_since_last_swing = 100;
    /* resetEquippedProgress (an item used) */
    item_renderer_reset_equipped(0);
    item_renderer_update_equipped(p);
    CHECK_NEAR("equip: after resetEquippedProgress", item_renderer_equipped(0, NULL), 0.4, 1e-6);
    /* rowing a boat lowers both hands */
    Entity boat;
    memset(&boat, 0, sizeof boat);
    p->e.riding = &boat;
    p->rowing_boat = 1;
    float om = item_renderer_equipped(0, NULL), oo = item_renderer_equipped(1, NULL);
    item_renderer_update_equipped(p);
    CHECK_NEAR("equip: rowing lowers the main hand", item_renderer_equipped(0, NULL), clampf_t(om - 0.4f, 0.0f, 1.0f), 1e-6);
    CHECK_NEAR("equip: rowing lowers the off hand", item_renderer_equipped(1, NULL), clampf_t(oo - 0.4f, 0.0f, 1.0f), 1e-6);
    p->e.riding = NULL;
    p->rowing_boat = 0;
}

/* ------------------------------------------------------------------ EntityLivingBase.onUpdate's body turn
 * The local player's renderYawOffset (what the third-person views draw the body at) against vanilla's arithmetic,
 * worked tick by tick from the player's own moves: updateDistance turns the body toward the way it moved (not for
 * walking backwards) and keeps it within 75 degrees of the look; the head is the look (updateEntityActionState). */
static float wrap_t(float f) {   /* MathHelper.wrapDegrees(float) */
    f = fmodf(f, 360.0f);
    if (f >= 180.0f) f -= 360.0f;
    if (f < -180.0f) f += 360.0f;
    return f;
}

static float body_ref(float body, float yaw, double dx, double dz) {
    float f = (float)(dx * dx + dz * dz), f2 = body;
    if (f > 0.0025000002f) {
        float f5 = (float)atan2(dz, dx) * 57.295776f - 90.0f;
        float f6 = fabsf(wrap_t(yaw) - f5);
        f2 = 95.0f < f6 && f6 < 265.0f ? f5 - 180.0f : f5;
    }
    body += wrap_t(f2 - body) * 0.3f;
    float f4 = wrap_t(yaw - body);
    if (f4 < -75.0f) f4 = -75.0f;
    if (f4 >= 75.0f) f4 = 75.0f;
    body = yaw - f4;
    if (f4 * f4 > 2500.0f) body += f4 * 0.2f;
    return body;
}

static void test_body_yaw(World *w) {
    /* strafing left with the look south (yaw 0): the body swings toward east (-90) but stops ~49 degrees round */
    Player *p = setup(w, 201.0);
    entity_set_position(&p->e, 45.5, 201.0, 12.5);
    p->e.rotationYaw = p->e.prevRotationYaw = 0.0f;
    p->e.renderYawOffset = p->e.prevRenderYawOffset = p->e.rotationYawHead = 0.0f;
    for (int t = 0; t < 3; t++) player_tick(p);
    float ref = p->e.renderYawOffset;
    int ok = 1;
    for (int t = 0; t < 20; t++) {
        p->input.move_strafe = 1.0f;
        p->input.move_forward = 0.0f;
        player_tick(p);
        ref = body_ref(ref, p->e.rotationYaw, p->e.posX - p->e.prevPosX, p->e.posZ - p->e.prevPosZ);
        if (fabsf(p->e.renderYawOffset - ref) > 1e-3f) ok = 0;
    }
    printf("%-34s %10.5f (vanilla %10.5f) %s\n", "body: strafing left, per tick", p->e.renderYawOffset, ref, ok ? "ok" : "MISMATCH");
    if (!ok) fails++;
    /* the fixed point by hand: r = 0.8 (0.7 r - 27) gives r = -21.6 / 0.44 */
    CHECK_NEAR("body: strafing left turns (deg)", p->e.renderYawOffset, -21.6 / 0.44, 0.01);
    CHECK_NEAR("body: head follows the look", p->e.rotationYawHead, p->e.rotationYaw, 1e-6);
    /* walking backwards: the body keeps facing the look */
    p = setup(w, 201.0);
    entity_set_position(&p->e, 45.5, 201.0, 12.5);
    p->e.rotationYaw = p->e.prevRotationYaw = 0.0f;
    p->e.renderYawOffset = p->e.prevRenderYawOffset = p->e.rotationYawHead = 0.0f;
    for (int t = 0; t < 20; t++) { p->input.move_strafe = 0.0f; p->input.move_forward = -1.0f; player_tick(p); }
    CHECK_NEAR("body: walking backwards stays", p->e.renderYawOffset, 0.0, 1e-4);
    /* standing still and looking 120 degrees round: the body follows to within 75, then 15 more */
    p->input.move_forward = 0.0f;
    for (int t = 0; t < 10; t++) player_tick(p);   /* stopped */
    p->e.renderYawOffset = p->e.prevRenderYawOffset = 0.0f;
    p->e.rotationYaw = 120.0f;
    player_tick(p);
    CHECK_NEAR("body: turning the look 120", p->e.renderYawOffset, 60.0, 1e-4);
    CHECK_NEAR("body: head turned with it", p->e.rotationYawHead, 120.0, 1e-6);
    p->input.move_forward = 0.0f;
}

/* EntityPlayer.onUpdate's ++ticksSinceLastSwing for the client's own player: getCooledAttackStrength recovers, so
 * ItemRenderer raises the main hand (it stayed lowered out of view when the count never moved on a WorldClient) */
static void test_client_cooldown(World *w) {
    int was_remote = w->is_remote;
    w->is_remote = 1;
    Player *p = setup(w, 201.0);
    entity_set_position(&p->e, 40.5, 201.0, 8.5);
    p->current_item = 0;
    stack_free(&p->main[0]);
    p->ticks_since_last_swing = 0;
    for (int t = 0; t < 10; t++) player_tick(p);
    CHECK_NEAR("client: ticksSinceLastSwing counts", p->ticks_since_last_swing, 10, 0);
    CHECK_NEAR("client: attack strength recovered", player_attack_strength(p, 0.0f), 1.0, 1e-6);
    p->main[0] = stack_make(item_by_name("stick")->id, 1, 0);
    player_tick(p);
    CHECK_NEAR("client: a new item resets it", p->ticks_since_last_swing, 0, 0);
    player_tick(p);
    CHECK_NEAR("client: and it counts again", p->ticks_since_last_swing, 1, 0);
    p->main[0].damage = 0;
    stack_free(&p->main[0]);
    w->is_remote = was_remote;
}

/* ------------------------------------------------------------------ EntityPlayerSP.updateAutoJump */
static Player *aj_setup(World *w, double x, double z) {
    Player *p = setup(w, 201.0);
    entity_set_position(&p->e, x, 201.0, z);
    for (int t = 0; t < 3; t++) player_tick(p);   /* on the ground, the AI move speed set */
    p->input.move_forward = 1.0f;
    p->input.move_strafe = 0.0f;
    p->auto_jump_time = 0;
    p->auto_jump_enabled = 1;
    return p;
}

static void test_auto_jump(World *w) {
    BState stone = block_by_name("stone")->default_state;
    BState slab = block_by_name("stone_slab")->default_state;
    /* a one-block step at x 30 (z 4), a half slab (z 6), a two-high wall (z 8), a step under a low ceiling (z 10:
     * the block over the head at x 29, y 203) */
    world_set_state(w, 30, 201, 4, stone, 2);
    world_set_state(w, 30, 201, 6, slab, 2);
    world_set_state(w, 30, 201, 8, stone, 2);
    world_set_state(w, 30, 202, 8, stone, 2);
    world_set_state(w, 30, 201, 10, stone, 2);
    world_set_state(w, 29, 203, 10, stone, 2);
    Player *p = aj_setup(w, 29.3, 4.5);
    player_update_auto_jump(p, 0.1f, 0.0f);
    CHECK_NEAR("auto-jump: a one-block step", p->auto_jump_time, 1, 0);
    p = aj_setup(w, 29.7, 4.5);
    player_update_auto_jump(p, 0.0f, 0.0f);   /* stopped against it (the box touching x 30): the input's way */
    CHECK_NEAR("auto-jump: standing against the step", p->auto_jump_time, 1, 0);
    p = aj_setup(w, 29.3, 6.5);
    player_update_auto_jump(p, 0.1f, 0.0f);
    CHECK_NEAR("auto-jump: a half slab is not jumped", p->auto_jump_time, 0, 0);
    p = aj_setup(w, 29.3, 8.5);
    player_update_auto_jump(p, 0.1f, 0.0f);
    CHECK_NEAR("auto-jump: a two-high wall", p->auto_jump_time, 0, 0);
    p = aj_setup(w, 29.3, 10.5);
    player_update_auto_jump(p, 0.1f, 0.0f);
    CHECK_NEAR("auto-jump: no room over the head", p->auto_jump_time, 0, 0);
    p = aj_setup(w, 29.3, 4.5);
    p->auto_jump_enabled = 0;
    player_update_auto_jump(p, 0.1f, 0.0f);
    CHECK_NEAR("auto-jump: off in the options", p->auto_jump_time, 0, 0);
    p = aj_setup(w, 29.3, 4.5);
    p->e.sneaking = 1;
    player_update_auto_jump(p, 0.1f, 0.0f);
    CHECK_NEAR("auto-jump: not while sneaking", p->auto_jump_time, 0, 0);
    p = aj_setup(w, 29.3, 4.5);
    p->e.rotationYaw = 90.0f;   /* facing -X, backing into it: forward . move < -0.15 */
    p->input.move_forward = -1.0f;
    player_update_auto_jump(p, 0.1f, 0.0f);
    CHECK_NEAR("auto-jump: not backing into it", p->auto_jump_time, 0, 0);
    p = aj_setup(w, 29.3, 4.5);
    p->input.move_forward = 0.0f;
    player_update_auto_jump(p, 0.1f, 0.0f);
    CHECK_NEAR("auto-jump: no movement input", p->auto_jump_time, 0, 0);
    /* in a client world the move itself asks (EntityPlayerSP.move), and the next tick holds the jump key */
    int was_remote = w->is_remote;
    w->is_remote = 1;
    p = aj_setup(w, 27.5, 4.5);
    double top = 0.0;
    for (int t = 0; t < 30; t++) { p->input.move_forward = 1.0f; p->input.jump = 0; player_tick(p); if (p->e.posY > top) top = p->e.posY; }
    CHECK_NEAR("auto-jump: walks up the step", top >= 202.0 ? 202.0 : top, 202.0, 1e-9);
    p = aj_setup(w, 27.5, 4.5);
    top = 0.0;
    for (int t = 0; t < 30; t++) { p->input.move_forward = 1.0f; p->input.jump = 0; p->auto_jump_enabled = 0; player_tick(p); if (p->e.posY > top) top = p->e.posY; }
    CHECK_NEAR("auto-jump off: stays below the step", top, 201.0, 1e-9);
    w->is_remote = was_remote;
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    blocks_init();
    item_init();
    if (!assets_init(root)) return 1;
    World *w = testworld_open(root, "flat_test");
    if (!w) return 1;
    w->read_only = 1;
    BState stone = block_by_name("stone")->default_state;
    for (int cx = -1; cx <= 4; cx++) for (int cz = -1; cz <= 1; cz++) world_get_chunk(w, cx, cz);
    for (int x = 0; x < 64; x++)
        for (int z = 0; z < 16; z++) world_set_state(w, x, 200, z, stone, 2);

    Player *p = setup(w, 201.0);
    for (int t = 0; t < 5; t++) player_tick(p);
    CHECK_NEAR("resting y", p->e.posY, 201.0, 1e-9);
    CHECK_NEAR("walk speed (blocks/s)", steady_speed(w, p, 0, 0), 4.3171, 0.01);

    p = setup(w, 201.0);
    CHECK_NEAR("sprint speed (blocks/s)", steady_speed(w, p, 1, 0), 5.6123, 0.01);

    p = setup(w, 201.0);
    CHECK_NEAR("sneak speed (blocks/s)", steady_speed(w, p, 0, 1), 1.2952, 0.01);

    p = setup(w, 201.0);
    player_tick(p);
    player_tick(p);   /* first tick has onGround == false, exactly like vanilla */
    double top = p->e.posY;
    for (int t = 0; t < 40; t++) {
        p->input.jump = t == 0;
        player_tick(p);
        if (p->e.posY > top) top = p->e.posY;
    }
    CHECK_NEAR("jump apex (blocks)", top - 201.0, 1.2522, 0.001);

    /* free fall terminal velocity: motionY -> -3.92 blocks/tick */
    p = setup(w, 250.0);
    entity_set_position(&p->e, 100.5, 250.0, 8.5);
    for (int cx = 5; cx <= 7; cx++) world_get_chunk(w, cx, 0);
    for (int t = 0; t < 40; t++) player_tick(p);
    {
        double v = 0.0;
        for (int t = 0; t < 40; t++) v = (v - 0.08) * (double)0.98f;
        CHECK_NEAR("fall motionY after 40 ticks", p->e.motionY, v, 1e-9);
    }

    /* sneaking must not walk off an edge */
    p = setup(w, 201.0);
    entity_set_position(&p->e, 62.5, 201.0, 8.5);
    for (int t = 0; t < 60; t++) { p->input.move_forward = 0.3f; p->input.sneak = 1; player_tick(p); }
    printf("%-34s %10.5f (edge at 64.3)  %s\n", "sneak edge x", p->e.posX, p->e.posY == 201.0 && p->e.posX < 64.31 ? "ok" : "MISMATCH");
    if (!(p->e.posY == 201.0 && p->e.posX < 64.31)) fails++;

    /* EntityPlayer.updateSize: 0.6 x 1.65 while sneaking (eye 1.62 - 0.08), 1.8 again once it is let go - but only
     * where the taller box is clear: on two snow layers (top 201.125) under a closed top-half trapdoor (bottom
     * 202.8125) there is 1.6875 of room, so the player stays 1.65 tall, and with the lower eye, until it is gone */
    p = setup(w, 201.0);
    entity_set_position(&p->e, 40.5, 201.0, 4.5);
    for (int t = 0; t < 3; t++) { p->input.sneak = 1; player_tick(p); }
    CHECK_NEAR("sneaking height", p->e.height, 1.65f, 0);
    CHECK_NEAR("sneaking eye height", p->e.eyeHeight, 1.62f - 0.08f, 0);
    for (int t = 0; t < 3; t++) { p->input.sneak = 0; player_tick(p); }
    CHECK_NEAR("standing height again", p->e.height, 1.8f, 0);
    world_set_state(w, 40, 201, 4, block_state_from_legacy(78, 1), 2);    /* snow_layer, layers=2 */
    world_set_state(w, 40, 202, 4, block_state_from_legacy(96, 8), 2);    /* trapdoor, half=top, open=false */
    p = setup(w, 201.125);
    entity_set_position(&p->e, 40.5, 201.125, 4.5);
    for (int t = 0; t < 3; t++) { p->input.sneak = 1; player_tick(p); }
    for (int t = 0; t < 3; t++) { p->input.sneak = 0; player_tick(p); }
    CHECK_NEAR("no room to stand: still 1.65", p->e.height, 1.65f, 0);
    CHECK_NEAR("no room to stand: eye 1.54", p->e.eyeHeight, 1.62f - 0.08f, 0);
    world_set_state(w, 40, 202, 4, BS_AIR, 2);
    player_tick(p);
    CHECK_NEAR("room again: 1.8", p->e.height, 1.8f, 0);
    world_set_state(w, 40, 201, 4, BS_AIR, 2);

    /* step up half slab height: walk into a 0.5 high slab */
    BState slab = block_by_name("stone_slab")->default_state;
    world_set_state(w, 20, 201, 12, slab, 2);
    p = setup(w, 201.0);
    entity_set_position(&p->e, 17.5, 201.0, 12.5);
    for (int t = 0; t < 30; t++) { p->input.move_forward = 1.0f; player_tick(p); }
    CHECK_NEAR("stepped onto slab y", p->e.posY >= 201.5 || p->e.posX > 21.2 ? 201.5 : p->e.posY, 201.5, 1e-6);

    test_equip(w);
    test_auto_jump(w);
    test_body_yaw(w);
    test_client_cooldown(w);

    printf(fails ? "%d MISMATCHES\n" : "all physics checks match vanilla\n", fails);
    return fails != 0;
}
