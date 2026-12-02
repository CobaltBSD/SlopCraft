/* test_vehicles.c - bodies (mod_lua_body.c: sc.bodies, sc.world.collision_boxes / liquids / entity_boxes,
 * sc.entities.push; mod_lua_body.lua: sc.physics) and the example mod built on them (docs/examples/mods/vehicles).
 *
 *   the API      tests/vehicles/vtest asserts what needs no world as it loads (quaternions, the rigid body's
 *                integration, the separating-axis test, rays, sc.bodies.register's refusals) and answers /vtest for what
 *                does: the block boxes with their slipperiness and covered faces, liquids, entity boxes, a probe body
 *                that falls onto a block and rests there, counts its ticks in its saved data, syncs two numbers, and
 *                comes back from its NBT with its orientation and data
 *   the physics  on a superflat world: the sedan settles on its four wheels, reaches 100 km/h in a sedan's time and a
 *                plausible top speed through its gears, stops from 100 km/h in a plausible distance, turns, does not
 *                pass through a wall at speed, meets another car head on without passing through it, pushes and hurts a
 *                pig; it floats in water and then sinks, as the kart does at once; the plane lifts off at a light
 *                plane's speed, climbs, and stalls with the stick held back
 *   the cost     a dozen vehicles driven at once: the time of a server tick's entity update
 *
 * Usage: test_vehicles [root]   (sh tests/run.sh vehicles, which runs it from build/ with root "..") */
#ifndef SC_HAVE_LUA
#define SC_HAVE_LUA 1
#endif
#include "../src/entity_internal.h"
#include "../src/mods.h"
#include "../src/assets.h"
#include "../src/item.h"
#include "../src/block.h"
#include "../src/world.h"
#include "../src/game.h"
#include "../src/commands.h"
#include "../src/util.h"
#include "../src/net.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void blocks_init(void);
extern int (*g_mods_command_hook)(const char *name, const char *sender, struct Entity *who, struct World *w, int perm,
                                  int argc, char **argv, void (*reply)(void *ctx, const char *text), void *ctx);

static int passes, fails;
#define CHECK(cond, ...) do { \
        if (cond) passes++; \
        else { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } \
    } while (0)

static char g_dir[1024];
static World *g_w;
static int g_ground;

static void rm_tree_cb(void *ctx, const char *name, int is_dir);
static void rm_tree(const char *path) {
    dir_list(path, rm_tree_cb, (void *)path);
    remove(path);
    rmdir(path);
}
static void rm_tree_cb(void *ctx, const char *name, int is_dir) {
    char p[1400];
    snprintf(p, sizeof p, "%s/%s", (const char *)ctx, name);
    if (is_dir) rm_tree(p);
    else remove(p);
}
typedef struct { const char *src, *dst; } CopyCtx;
static void copy_tree(const char *src, const char *dst);
static void copy_cb(void *ctx, const char *name, int is_dir) {
    const CopyCtx *c = ctx;
    char s[1400], d[1400];
    snprintf(s, sizeof s, "%s/%s", c->src, name);
    snprintf(d, sizeof d, "%s/%s", c->dst, name);
    if (is_dir) { copy_tree(s, d); return; }
    size_t len = 0;
    uint8_t *data = file_read(s, &len);
    if (!data || !file_write(d, data, len)) { printf("FAIL could not copy %s\n", s); fails++; }
    free(data);
}
static void copy_tree(const char *src, const char *dst) {
    CopyCtx c = {src, dst};
    dir_create_all(dst);
    dir_list(src, copy_cb, &c);
}

static char g_reply[8192];
static void reply(void *ctx, const char *text) { (void)ctx; snprintf(g_reply, sizeof g_reply, "%s", text); }

/* a command line, "name arg arg ...", run as an operator; the answer in g_reply */
static const char *cmd(const char *fmt, ...) {
    char line[512], *argv[16];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    int argc = 0;
    for (char *t = strtok(line, " "); t && argc < 16; t = strtok(NULL, " ")) argv[argc++] = t;
    g_reply[0] = 0;
    if (!g_mods_command_hook || g_mods_command_hook(argv[0], "Tester", NULL, g_w, 4, argc - 1, argv + 1, reply, NULL) != 1)
        snprintf(g_reply, sizeof g_reply, "(the command failed)");
    return g_reply;
}

static double num(const char *s, const char *key) {
    char k[64];
    snprintf(k, sizeof k, " %s=", key);
    const char *p = strstr(s, k);
    if (!p && !strncmp(s, key, strlen(key)) && s[strlen(key)] == '=') p = s - 1;
    return p ? atof(p + strlen(k)) : NAN;
}

static int spawn(const char *kind, double x, double y, double z, double yaw) {
    int id = -1;
    sscanf(cmd("vehicles spawn %s %.3f %.3f %.3f %.3f", kind, x, y, z, yaw), "id %d", &id);
    return id;
}
static const char *state(int id) { return cmd("vehicles state %d", id); }

static void tick(int n) {
    for (int i = 0; i < n; i++) world_update_entities(g_w);
}
static Entity *ent(int id) { return world_entity_by_id(g_w, id); }
/* a vehicle that ran past the loaded strip goes back along z, as a /tp would (its body adopts the move) */
static void wrap(int id, double limit, double back) {
    Entity *e = ent(id);
    if (e && e->posZ > limit) entity_set_position(e, e->posX, e->posY, e->posZ - back);
}
static void fill(int x0, int y0, int z0, int x1, int y1, int z1, const char *block) {
    BState s = block_by_name(block) ? block_by_name(block)->default_state : BS_AIR;
    for (int x = x0; x <= x1; x++)
        for (int y = y0; y <= y1; y++)
            for (int z = z0; z <= z1; z++) world_set_state(g_w, x, y, z, s, 2);
}

/* ------------------------------------------------------------------ the API (tests/vehicles/vtest) */
static void test_api(void) {
    CHECK(!strcmp(cmd("vtest boxes"), "ok"), "collision boxes: %s", g_reply);
    CHECK(!strcmp(cmd("vtest liquids"), "ok"), "liquids: %s", g_reply);
    CHECK(!strcmp(cmd("vtest entities"), "ok"), "entity boxes: %s", g_reply);
    tick(1);
    int id = -1;
    sscanf(cmd("vtest spawn"), "id %d", &id);
    CHECK(id > 0, "the probe spawned: %s", g_reply);
    tick(40);
    const char *s = cmd("vtest probe %d", id);
    CHECK(fabs(num(s, "y") - 10.0) < 0.02, "the probe fell onto the stone's top (y 10): %s", s);
    CHECK(fabs(num(s, "x") - 1030.5) < 0.05 && fabs(num(s, "z") - 1000.5) < 0.05, "and stayed there: %s", s);
    CHECK(fabs(num(s, "yaw") - 30.0) < 0.1, "with the yaw it was spawned with: %s", s);
    CHECK(num(s, "ticks") == 40, "its on_tick ran each tick: %s", s);
    CHECK(strstr(s, "sync=40,42.5") != NULL, "its sync numbers: %s", s);
    Entity *e = ent(id);
    CHECK(e && (e->type->flags & ETF_BODY), "a body's entity has ETF_BODY");
    if (!e) return;
    CHECK(fabs(e->rotationYaw - 30.0f) < 0.1f, "the entity's yaw follows the orientation (%.3f)", e->rotationYaw);
    CHECK(e->bb.minY > 9.98 && e->bb.maxY < 11.03, "its box is the turned box's (%.3f..%.3f)", e->bb.minY, e->bb.maxY);
    /* a player's box stands on it: its solid boxes are in the world's collision boxes for an entity */
    {
        BoxList l = {0};
        Entity *pig = world_spawn_mob_at(g_w, "minecraft:pig", 1030.5, 11.5, 1000.5);
        world_get_collision_boxes(g_w, pig, aabb(1030.0, 10.5, 1000.0, 1031.0, 11.2, 1001.0), &l);
        CHECK(l.count == 1 && fabs(l.boxes[0].maxY - 11.0) < 0.02, "a mob meets the body's box (%d boxes)", l.count);
        free(l.boxes);
        if (pig) entity_set_dead(pig);
    }
    /* saved and loaded: the orientation, and the mod's data */
    Nbt *tag = entity_to_nbt(e, "");
    const Nbt *b = tag ? nbt_get(tag, "SlopCraftBody") : NULL;
    CHECK(b != NULL, "the body's own compound is saved");
    const Nbt *data = b ? nbt_get(b, "Data") : NULL;
    CHECK(data && nbt_get(data, "ticks"), "with the mod's data");
    float qw = b ? nbt_float(b, "qw", 0) : 0;
    CHECK(fabs(qw - cos(-30.0 * M_PI / 360.0)) < 2e-3, "and its orientation (qw %.5f)", qw);
    entity_set_dead(e);
    tick(1);
    Entity *back = tag ? entity_create_from_nbt(g_w, tag, 1) : NULL;
    CHECK(back && (back->type->flags & ETF_BODY), "it loads back as a body");
    if (back) {
        tick(1);
        s = cmd("vtest probe %d", back->id);
        CHECK(num(s, "ticks") == 41, "its data came back (ticks %g): %s", num(s, "ticks"), s);
        CHECK(fabs(num(s, "yaw") - 30.0) < 0.1 && fabs(num(s, "y") - 10.0) < 0.02, "and its pose: %s", s);
        entity_set_dead(back);
    }
    nbt_free(tag);
    tick(1);
}

/* ------------------------------------------------------------------ the sedan */
static void test_car(void) {
    double g = g_ground;
    int id = spawn("car", 0.5, g + 0.3, 0.5, 0);
    CHECK(id > 0, "a car spawned: %s", g_reply);
    tick(60);
    const char *s = state(id);
    CHECK(num(s, "wheels") == 4, "it stands on four wheels: %s", s);
    CHECK(fabs(num(s, "y") - g) < 0.06 && num(s, "up") > 0.999 && num(s, "speed") < 0.05, "level and still on the ground: %s", s);
    /* full throttle: 0-100 km/h, the top speed */
    cmd("vehicles drive %d 1 0 0 1400", id);
    double t100 = -1, vmax = 0;
    int gear_max = 0;
    for (int t = 1; t <= 1400; t++) {
        tick(1);
        wrap(id, 560, 480);
        if (t % 5) continue;
        s = state(id);
        double v = num(s, "forward");
        if (v > vmax) vmax = v;
        if (num(s, "gear") > gear_max) gear_max = (int)num(s, "gear");
        if (t100 < 0 && v >= 100 / 3.6) t100 = t / 20.0;
    }
    printf("vehicles: the sedan: 0-100 km/h in %.1f s, top speed %.1f m/s (%.0f km/h), top gear %d\n", t100, vmax, vmax * 3.6, gear_max);
    CHECK(t100 > 6.0 && t100 < 14.0, "0-100 km/h in a sedan's time (%.1f s)", t100);
    CHECK(vmax > 45 && vmax < 75, "a sedan's top speed (%.1f m/s)", vmax);
    CHECK(gear_max >= 5, "through its gears (%d)", gear_max);
    s = state(id);
    CHECK(num(s, "up") > 0.98 && num(s, "wheels") == 4, "upright at speed: %s", s);
    cmd("vehicles clear");
    tick(1);

    /* braking from 100 km/h */
    id = spawn("car", 0.5, g + 0.3, 0.5, 0);
    tick(20);
    cmd("vehicles drive %d 1 0 0 600", id);
    double z0 = 0, x0 = 0;
    for (int t = 0; t < 600; t++) {
        tick(1);
        s = state(id);
        if (num(s, "forward") >= 100 / 3.6) { z0 = num(s, "z"); x0 = num(s, "x"); break; }
    }
    cmd("vehicles drive %d 0 0 1 400", id);
    int stopped = -1;
    for (int t = 1; t <= 400; t++) {
        tick(1);
        s = state(id);
        if (num(s, "speed") < 0.05) { stopped = t; break; }
    }
    double dist = num(s, "z") - z0;
    printf("vehicles: the sedan stops from 100 km/h in %.1f m (%.2f s)\n", dist, stopped / 20.0);
    CHECK(stopped > 0 && dist > 30 && dist < 60, "a plausible stopping distance from 100 km/h (%.1f m, %d ticks)", dist, stopped);
    CHECK(fabs(num(s, "x") - x0) < 1.5 && num(s, "up") > 0.98, "straight and level under braking: %s", s);

    /* turning left: from facing south (yaw 0) towards the east (yaw -90) */
    cmd("vehicles drive %d 0.4 1 0 60", id);
    double yaw0 = num(state(id), "yaw");
    tick(60);
    s = state(id);
    CHECK(num(s, "yaw") - yaw0 < -30 && num(s, "up") > 0.9 && num(s, "vx") > 0.5, "it turns left and stays on its wheels: %s", s);
    cmd("vehicles clear");
    tick(1);
}

/* ------------------------------------------------------------------ walls, other cars, pigs */
static void test_collisions(void) {
    double g = g_ground;
    /* a wall one block thick across the road at z 300, met at full throttle */
    fill(-14, g_ground, 300, 14, g_ground + 3, 300, "minecraft:stone");
    int id = spawn("car", 0.5, g + 0.3, 0.5, 0);
    tick(20);
    cmd("vehicles drive %d 1 0 0 900", id);
    double zmax = -1e9, vhit = 0, last_v = 0;
    for (int t = 0; t < 900; t++) {
        tick(1);
        const char *s = state(id);
        double z = num(s, "z"), v = num(s, "forward");
        if (z > zmax) zmax = z;
        if (last_v - v > 5 && vhit == 0) vhit = last_v;
        last_v = v;
    }
    const char *s = state(id);
    printf("vehicles: the sedan met the wall at %.1f m/s; its front got to z %.2f (the wall is z 300..301)\n", vhit, zmax + 2.27);
    CHECK(vhit > 25, "it met the wall fast (%.1f m/s)", vhit);
    CHECK(zmax + 2.27 < 300.3, "it did not pass into or through the wall (front at %.2f)", zmax + 2.27);
    CHECK(num(s, "health") < 100, "the crash hurt it: %s", s);
    cmd("vehicles clear");
    fill(-14, g_ground, 300, 14, g_ground + 3, 300, "minecraft:air");
    tick(1);

    /* head on: two cars driving at each other */
    int a = spawn("car", 40.5, g + 0.3, 100.5, 0), b = spawn("car", 40.5, g + 0.3, 170.5, 180);
    tick(20);
    cmd("vehicles drive %d 1 0 0 400", a);
    cmd("vehicles drive %d 1 0 0 400", b);
    double gap_min = 1e9;
    for (int t = 0; t < 400; t++) {
        tick(1);
        double gap = num(state(b), "z") - num(state(a), "z");
        if (gap < gap_min) gap_min = gap;
    }
    printf("vehicles: two sedans head on: their centres came within %.2f m (4.5 m long each)\n", gap_min);
    CHECK(gap_min > 3.0, "they met and did not pass through each other (closest %.2f m)", gap_min);
    cmd("vehicles clear");
    tick(1);

    /* a pig in the road */
    Entity *pig = world_spawn_mob_at(g_w, "minecraft:pig", -40.5, g, 60.5);
    int pig_id = pig ? pig->id : -1;
    id = spawn("car", -40.5, g + 0.3, 0.5, 0);
    tick(10);
    cmd("vehicles drive %d 1 0 0 300", id);
    tick(300);
    /* looked up again, not kept: a pig the car killed has left the world by now and its Entity is freed */
    pig = pig_id >= 0 ? world_entity_by_id(g_w, pig_id) : NULL;
    CHECK(pig_id >= 0 && (!pig || pig->isDead || pig->health < 10.0f || fabs(pig->posX + 40.5) > 0.6 || pig->posZ > 64),
          "the pig was pushed or hurt (health %.1f at %.1f %.1f)", pig ? pig->health : 0, pig ? pig->posX : 0, pig ? pig->posZ : 0);
    cmd("vehicles clear");
    tick(1);
}

/* ------------------------------------------------------------------ water */
static void test_water(void) {
    int g = g_ground;
    /* a pool on the ground: a stone floor and walls, four blocks of water */
    fill(59, g, 19, 73, g + 5, 33, "minecraft:stone");
    fill(60, g + 1, 20, 72, g + 5, 32, "minecraft:air");
    fill(60, g + 1, 20, 72, g + 4, 32, "minecraft:water");
    g += 5;
    int car = spawn("car", 66.5, g + 0.5, 26.5, 0);
    int kart = spawn("kart", 63.0, g + 0.5, 22.0, 90);
    tick(100);
    const char *s = state(car);
    double y_float = num(s, "y");
    printf("vehicles: the sedan in 4 m of water: after 5 s its floor is at %.2f (the surface %.2f)\n", y_float + 0.28, g - 1 + 8.0 / 9.0);
    CHECK(y_float > g - 2.6, "the sedan floats at first: %s", s);
    s = state(kart);
    CHECK(num(s, "y") < g - 3.5, "the kart sinks at once: %s", s);
    for (int t = 0; t < 17; t++) {
        tick(100);
    }
    s = state(car);
    CHECK(num(s, "y") < g - 3.5, "flooded, the sedan sinks to the bottom: %s", s);
    CHECK(num(s, "seal") < 0.3, "its cabin flooded: %s", s);
    cmd("vehicles clear");
    tick(1);
}

/* ------------------------------------------------------------------ the plane */
/* the aileron that holds the wings level (the pilot's hands): roll right (-) while the left wing is low */
static double level(int id) {
    double l = num(state(id), "lefty");
    return l != l ? 0 : (l * 4 < -1 ? -1 : l * 4 > 1 ? 1 : l * 4);
}
static void test_plane(void) {
    double g = g_ground;
    int id = spawn("plane", -80.5, g + 0.3, 0.5, 0);
    tick(60);
    const char *s = state(id);
    CHECK(num(s, "wheels") == 3 && fabs(num(s, "y") - g) < 0.08, "the plane stands on its three wheels: %s", s);
    double vlift = -1;
    int t;
    for (t = 0; t < 1200 && vlift < 0; t++) {
        s = state(id);
        double v = num(s, "speed");
        cmd("vehicles fly %d 1 %s 0 0 2", id, v >= 25 ? "0.7" : "0");
        tick(1);
        wrap(id, 560, 480);
        s = state(id);
        if (num(s, "wheels") == 0 && num(s, "agl") > 0.3) vlift = num(s, "speed");
    }
    printf("vehicles: the plane lifts off at %.1f m/s (%.0f km/h) after %.1f s\n", vlift, vlift * 3.6, t / 20.0);
    CHECK(vlift > 22 && vlift < 36, "a light plane's lift-off speed (%.1f m/s)", vlift);
    /* climb out at a gentle angle, then a level-ish cruise */
    double y0 = num(s, "y");
    for (t = 0; t < 500; t++) {
        cmd("vehicles fly %d 1 0.12 %.3f 0 2", id, level(id));
        tick(1);
        wrap(id, 560, 480);
    }
    s = state(id);
    printf("vehicles: 25 s after lift-off: %.0f m up at %.1f m/s\n", num(s, "y") - y0, num(s, "speed"));
    CHECK(num(s, "y") - y0 > 40 && num(s, "speed") > 22, "it climbs away: %s", s);
    CHECK(num(s, "up") > 0.7, "the right way up: %s", s);
    /* power off, the stick held back: the angle of attack goes past the stall */
    double aoa_max = -90, vy_min = 0;
    int stalled = 0;
    for (t = 0; t < 300; t++) {
        cmd("vehicles fly %d 0 1 %.3f 0 2", id, level(id));
        tick(1);
        wrap(id, 560, 480);
        s = state(id);
        if (num(s, "agl") < 5) continue;   /* in the air: what happens after it comes down is not a stall */
        if (num(s, "aoa") > aoa_max) aoa_max = num(s, "aoa");
        if (num(s, "stalled") > 0) stalled++;
        if (num(s, "vy") < vy_min) vy_min = num(s, "vy");
    }
    printf("vehicles: stick back, power off: the angle of attack reached %.1f degrees, stalled %d of 300 ticks, falling at %.1f m/s at worst\n", aoa_max, stalled, vy_min);
    CHECK(aoa_max > 15 && aoa_max < 60 && stalled > 0, "it stalls at a high angle of attack (%.1f degrees, %d ticks)", aoa_max, stalled);
    CHECK(vy_min < -8, "stalled, it falls (%.1f m/s at worst)", vy_min);
    cmd("vehicles clear");
    tick(1);
}

/* ------------------------------------------------------------------ a dozen at once */
static void test_cost(void) {
    double g = g_ground;
    static const char *const kinds[] = {"car", "car", "car", "car", "truck", "truck", "kart", "kart", "plane", "plane", "car", "truck"};
    int ids[12];
    double base = 0;
    for (int t = 0; t < 100; t++) {
        double t0 = net_time();
        world_update_entities(g_w);
        base += net_time() - t0;
    }
    printf("vehicles: the world's entity update with no vehicle: %.3f ms a tick\n", base / 100 * 1000);
    for (int i = 0; i < 12; i++) ids[i] = spawn(kinds[i], -100.5 + i * 18, g + 0.3, 0.5, 0);
    tick(20);
    for (int i = 0; i < 12; i++) {
        if (!strcmp(kinds[i], "plane")) cmd("vehicles fly %d 1 0 0 0 400", ids[i]);
        else cmd("vehicles drive %d 1 %s 0 400", ids[i], i % 3 ? "0" : "0.3");
    }
    double total = 0, worst = 0;
    for (int t = 0; t < 400; t++) {
        double t0 = net_time();
        world_update_entities(g_w);
        double dt = net_time() - t0;
        total += dt;
        if (dt > worst) worst = dt;
        for (int i = 0; i < 12; i++) wrap(ids[i], 560, 480);
    }
    printf("vehicles: twelve vehicles driven at once: %.2f ms a tick on average, %.2f ms at worst\n", total / 400 * 1000, worst * 1000);
    CHECK(total / 400 < 0.012, "a dozen vehicles cost a server tick little (%.2f ms)", total / 400 * 1000);
    /* parked, they sleep */
    for (int i = 0; i < 12; i++) cmd("vehicles drive %d 0 0 1 100", ids[i]);
    tick(400);
    total = 0;
    for (int t = 0; t < 100; t++) {
        double t0 = net_time();
        world_update_entities(g_w);
        total += net_time() - t0;
    }
    printf("vehicles: the same twelve parked: %.3f ms a tick\n", total / 100 * 1000);
    cmd("vehicles clear");
    tick(1);
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    char path[1200], src[1200];
    setvbuf(stdout, NULL, _IONBF, 0);
    snprintf(g_dir, sizeof g_dir, "%s/build/tmp/vehiclestest", root);
    rm_tree(g_dir);
    snprintf(path, sizeof path, "%s/mods/vtest", g_dir);
    snprintf(src, sizeof src, "%s/tests/vehicles/vtest", root);
    copy_tree(src, path);
    snprintf(path, sizeof path, "%s/mods/vehicles", g_dir);
    snprintf(src, sizeof src, "%s/docs/examples/mods/vehicles", root);
    copy_tree(src, path);

    mods_init(g_dir);
    CHECK(mods_count() == 2, "both mods loaded (%d; vtest's asserts are in tests/vehicles/vtest/init.lua - see the log)", mods_count());
    blocks_init();
    item_init();
    if (!assets_init(root)) { printf("assets_init(%s) failed\n", root); return 1; }
    entity_types_init();
    commands_init();
    CHECK(entity_type_by_name("vehicles:car") && (entity_type_by_name("vehicles:car")->flags & ETF_BODY), "the car is a body type");

    if (mods_count() == 2) {
        snprintf(path, sizeof path, "%s/world", g_dir);
        g_w = world_create(path, "v", 20261126LL, 1, "flat");
        g_game.world = g_w;
        ModEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.type = MOD_EV_WORLD_LOAD;
        ev.w = g_w;
        mods_fire(&ev);
        for (int cx = -9; cx <= 8; cx++)
            for (int cz = -4; cz <= 40; cz++) world_get_chunk(g_w, cx, cz);
        for (int cx = 60; cx <= 66; cx++)
            for (int cz = 60; cz <= 66; cz++) world_get_chunk(g_w, cx, cz);
        g_ground = world_get_height(g_w, 0, 0);
        printf("vehicles: a superflat world, ground at y %d\n", g_ground);
        test_api();
        test_car();
        test_collisions();
        test_water();
        test_plane();
        test_cost();
        world_close(g_w);
        g_game.world = NULL;
    }
    mods_shutdown();
    printf("test_vehicles: %d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
