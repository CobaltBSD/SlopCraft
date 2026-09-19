/* spawner.c - WorldEntitySpawner (natural spawning around players, chunk-generation animal spawning), Biome spawn
 * lists, EntitySpawnPlacementRegistry, and structure mob placement for world generation. */
#include "entity_internal.h"
#include "gen.h"

typedef struct { const char *name; int weight, min, max; } SpawnEntry;
typedef struct { SpawnEntry e[12]; int n; } SpawnList;

static void add(SpawnList *l, const char *name, int weight, int min, int max) {
    if (l->n >= 12) return;
    l->e[l->n].name = name; l->e[l->n].weight = weight; l->e[l->n].min = min; l->e[l->n].max = max;
    l->n++;
}
static void remove_named(SpawnList *l, const char *name) {
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->e[i].name, name)) { memmove(&l->e[i], &l->e[i + 1], sizeof(SpawnEntry) * (size_t)(l->n - i - 1)); l->n--; i--; }
}

/* Biome constructors: default lists then per-class changes. Mutated biomes (id >= 128) share their parent's class. */
/* ChunkGenerator*.getPossibleCreatures structure part: swamp huts, ocean monuments and nether fortresses replace the
 * biome's monster list entirely. Vanilla asks each MapGenStructure whether the position is inside one of its
 * components; the generator exposes structs_find_nearest (gen.h), so the test here is "the nearest structure of that
 * kind is close enough to be the one covering this position", using vanilla's own component extents.
 * Approximation: the nether fortress test is the position's block being nether brick with a fortress start within
 * one structure spacing, rather than an exact component bounding box test. */
static void structure_monsters(const char *const *names, const int *weights, const int *mins, const int *maxs, int n, SpawnList *out) {
    memset(out, 0, sizeof *out);
    for (int i = 0; i < n; i++) add(out, names[i], weights[i], mins[i], maxs[i]);
}

static int nearest_structure_within(World *w, const char *name, int x, int z, int lo, int hi) {
    if (!w->generator) return 0;
    int sx, sz;
    if (!structs_find_nearest(w->generator, w, name, x, z, &sx, &sz)) return 0;
    int dx = x - sx, dz = z - sz;
    return dx >= lo && dx <= hi && dz >= lo && dz <= hi;
}

/* 1 if a structure list was written to out */
static int structure_spawn_list(World *w, int cat, int x, int y, int z, SpawnList *out) {
    if (cat != CAT_MONSTER) return 0;
    if (w->dimension == -1) {
        /* ChunkGeneratorHell.getPossibleCreatures: MapGenNetherBridge.getSpawnList */
        if (BS_ID(world_get_state(w, x, y - 1, z)) != 112) return 0;   /* nether_brick */
        if (!nearest_structure_within(w, "Fortress", x, z, -112, 112)) return 0;
        static const char *const names[] = {"blaze", "zombie_pigman", "wither_skeleton", "skeleton", "magma_cube"};
        static const int weights[] = {10, 5, 8, 2, 3}, mins[] = {2, 4, 5, 5, 4}, maxs[] = {3, 4, 5, 5, 4};
        structure_monsters(names, weights, mins, maxs, 5, out);
        return 1;
    }
    if (w->dimension != 0 || !w->info.map_features) return 0;
    /* MapGenScatteredFeature.isSwampHut: a scattered feature ("Temple") whose first component is a SwampHut, which is
     * exactly the scattered feature generated in a swampland biome. The hut fits inside its structure chunk. */
    int biome = world_get_biome(w, x, z);
    if ((biome == 6 || biome == 134) && nearest_structure_within(w, "Temple", x, z, -8, 7)) {
        static const char *const names[] = {"witch"};
        static const int weights[] = {1}, mins[] = {1}, maxs[] = {1};
        structure_monsters(names, weights, mins, maxs, 1, out);
        return 1;
    }
    /* StructureOceanMonument: the start's bounding box is 58x58 starting at (cx * 16 + 8 - 29) */
    if (nearest_structure_within(w, "Monument", x, z, -29, 28)) {
        static const char *const names[] = {"guardian"};
        static const int weights[] = {1}, mins[] = {2}, maxs[] = {4};
        structure_monsters(names, weights, mins, maxs, 1, out);
        return 1;
    }
    return 0;
}

static void biome_spawn_list(int biome, int cat, SpawnList *out) {
    memset(out, 0, sizeof *out);
    int b = biome >= 128 ? biome - 128 : biome;
    if (biome == 140) b = 12;
    if (biome == 155 || biome == 156) b = 27;
    if (biome == 132) b = -132;   /* flower forest */
    if (b == 8) {   /* hell */
        if (cat == CAT_MONSTER) { add(out, "ghast", 50, 4, 4); add(out, "zombie_pigman", 100, 4, 4); add(out, "magma_cube", 2, 4, 4); add(out, "enderman", 1, 4, 4); }
        return;
    }
    if (b == 9) {   /* the end */
        if (cat == CAT_MONSTER) add(out, "enderman", 10, 4, 4);
        return;
    }
    if (biome == 127) return;   /* void */
    if (b == 14 || b == 15) {   /* mushroom island */
        if (cat == CAT_CREATURE) add(out, "mooshroom", 8, 4, 8);
        if (cat == CAT_AMBIENT) add(out, "bat", 10, 8, 8);
        return;
    }
    switch (cat) {
    case CAT_CREATURE:
        add(out, "sheep", 12, 4, 4); add(out, "pig", 10, 4, 4); add(out, "chicken", 10, 4, 4); add(out, "cow", 8, 4, 4);
        break;
    case CAT_MONSTER:
        add(out, "spider", 100, 4, 4); add(out, "zombie", 95, 4, 4); add(out, "zombie_villager", 5, 1, 1); add(out, "skeleton", 100, 4, 4);
        add(out, "creeper", 100, 4, 4); add(out, "slime", 100, 4, 4); add(out, "enderman", 10, 1, 4); add(out, "witch", 5, 1, 1);
        break;
    case CAT_WATER_CREATURE: add(out, "squid", 10, 4, 4); break;
    case CAT_AMBIENT: add(out, "bat", 10, 8, 8); break;
    }
    switch (b) {
    case 0: case 10: case 24:                     /* oceans */
    case 7: case 11:                              /* rivers */
    case 16: case 26: case 25:                    /* beaches */
    case 37: case 38: case 39:                    /* mesa */
        if (cat == CAT_CREATURE) out->n = 0;
        break;
    case 1:                                       /* plains */
        if (cat == CAT_CREATURE) { add(out, "horse", 5, 2, 6); add(out, "donkey", 1, 1, 3); }
        break;
    case 2: case 17:                              /* desert */
        if (cat == CAT_CREATURE) { out->n = 0; add(out, "rabbit", 4, 2, 3); }
        if (cat == CAT_MONSTER) {
            remove_named(out, "zombie"); remove_named(out, "zombie_villager");
            add(out, "zombie", 19, 4, 4); add(out, "zombie_villager", 1, 1, 1); add(out, "husk", 80, 4, 4);
        }
        break;
    case 3: case 20: case 34:                     /* extreme hills */
        if (cat == CAT_CREATURE) add(out, "llama", 5, 4, 6);
        break;
    case 4: case 18:                              /* forest */
        if (cat == CAT_CREATURE) add(out, "wolf", 5, 4, 4);
        break;
    case -132:                                    /* flower forest */
        if (cat == CAT_CREATURE) add(out, "rabbit", 4, 2, 3);
        break;
    case 5: case 19: case 30: case 31: case 32: case 33:   /* taiga, cold taiga, mega taiga */
        if (cat == CAT_CREATURE) { add(out, "wolf", 8, 4, 4); add(out, "rabbit", 4, 2, 3); }
        break;
    case 6:                                       /* swamp */
        if (cat == CAT_MONSTER) add(out, "slime", 1, 1, 1);
        break;
    case 12: case 13:                             /* ice plains / mountains */
        if (cat == CAT_CREATURE) { out->n = 0; add(out, "rabbit", 10, 2, 3); add(out, "polar_bear", 1, 1, 2); }
        if (cat == CAT_MONSTER) { remove_named(out, "skeleton"); add(out, "stray", 80, 4, 4); add(out, "skeleton", 20, 4, 4); }
        break;
    case 21: case 22: case 23:                    /* jungle */
        if (cat == CAT_MONSTER) add(out, "ocelot", 2, 1, 1);
        if (cat == CAT_CREATURE) { add(out, "parrot", 40, 1, 2); add(out, "chicken", 10, 4, 4); }
        break;
    case 35: case 36:                             /* savanna */
        if (cat == CAT_CREATURE) { add(out, "horse", 1, 2, 6); add(out, "donkey", 1, 1, 1); }
        break;
    default: break;
    }
}

/* WorldServer.getPossibleCreatures -> IChunkGenerator.getPossibleCreatures */
static void possible_creatures(World *w, int cat, int x, int y, int z, SpawnList *out) {
    if (structure_spawn_list(w, cat, x, y, z, out)) return;
    biome_spawn_list(world_get_biome(w, x, z), cat, out);
}

/* getPossibleCreatures for callers outside this file (tests): writes up to max names / weights, returns the count. */
int spawner_possible_creatures(World *w, int cat, int x, int y, int z, const char **names, int *weights, int max) {
    SpawnList l;
    possible_creatures(w, cat, x, y, z, &l);
    int n = l.n < max ? l.n : max;
    for (int i = 0; i < n; i++) { if (names) names[i] = l.e[i].name; if (weights) weights[i] = l.e[i].weight; }
    return n;
}

static float biome_spawning_chance(int biome) {
    return (biome == 12 || biome == 13 || biome == 140) ? 0.07f : 0.1f;
}

static const SpawnEntry *weighted_pick(const SpawnList *l, JRandom *r) {
    int total = 0;
    for (int i = 0; i < l->n; i++) total += l->e[i].weight;
    if (total <= 0) return NULL;
    int k = jr_next_int_n(r, total);
    for (int i = 0; i < l->n; i++) {
        k -= l->e[i].weight;
        if (k < 0) return &l->e[i];
    }
    return NULL;
}

/* EntitySpawnPlacementRegistry */
int entity_spawn_placement(const EntityType *t) {
    if (!t) return 0;
    const char *n = t->name;
    if (!strcmp(n, "minecraft:squid") || !strcmp(n, "minecraft:guardian") || !strcmp(n, "minecraft:elder_guardian")) return 1;
    return 0;
}

static int valid_empty_spawn_block(BState s) {
    const Block *b = bs_block(s);
    if (blk_is_block_normal_cube(s)) return 0;
    if (b->cls->can_provide_power && b->cls->can_provide_power(b, s)) return 0;
    if (b->material->liquid) return 0;
    int id = BS_ID(s);
    return !(id == ID_RAIL || id == 27 || id == 28 || id == 157);
}

/* WorldEntitySpawner.canCreatureTypeSpawnAtLocation */
int spawner_can_creature_type_spawn_at(int placement, World *w, int x, int y, int z) {
    if (y < 0 || y >= 256) return 0;
    BState s = world_get_state(w, x, y, z);
    if (placement == 1) {
        return blk_material(s) == &MAT_WATER && blk_material(world_get_state(w, x, y - 1, z)) == &MAT_WATER &&
               !blk_is_normal_cube(world_get_state(w, x, y + 1, z));
    }
    BState down = world_get_state(w, x, y - 1, z);
    const Block *db = bs_block(down);
    if (!db->cls->is_top_solid(db, down)) return 0;
    int id = db->id;
    return id != ID_BEDROCK && id != ID_BARRIER && valid_empty_spawn_block(s) && valid_empty_spawn_block(world_get_state(w, x, y + 1, z));
}

static int category_of(const Entity *e) {
    if (!e->type || !e->lv) return -1;
    return e->type->category;
}

/* World.countEntities(Class): entities whose isNoDespawnRequired() is true are not counted against the cap. */
static int count_category(World *w, int cat) {
    int n = 0;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->isDead || e->kind == ENT_PLAYER || category_of(e) != cat) continue;
        if (e->lv && e->lv->persistence_required) continue;
        n++;
    }
    return n;
}

static int in_list(const SpawnList *l, const SpawnEntry *e) {
    for (int i = 0; i < l->n; i++) if (!strcmp(l->e[i].name, e->name)) return 1;
    return 0;
}

typedef struct { int cx, cz; } CPos;

#define math_random java_math_random   /* the shared java.lang.Math.random() stream (entity.c) */

/* WorldEntitySpawner.findChunksForSpawning */
static int find_chunks_for_spawning(World *w, int hostile, int peaceful, int animals) {
    if (!hostile && !peaceful) return 0;
    CPos *chunks = NULL;
    int count = 0, cap = 0, eligible_total = 0;
    for (int p = 0; p < world_entity_count(w); p++) {
        Entity *pl = world_entity_at(w, p);
        if (pl->kind != ENT_PLAYER || !pl->player || pl->player->game_type == 3) continue;
        int j = floor_i(pl->posX / 16.0), k = floor_i(pl->posZ / 16.0);
        for (int i1 = -8; i1 <= 8; i1++)
            for (int j1 = -8; j1 <= 8; j1++) {
                int edge = i1 == -8 || i1 == 8 || j1 == -8 || j1 == 8;
                int cx = j + i1, cz = k + j1, dup = 0;
                for (int q = 0; q < count; q++) if (chunks[q].cx == cx && chunks[q].cz == cz) { dup = 1; break; }
                if (dup) continue;
                eligible_total++;
                if (edge || !world_get_chunk_if_loaded(w, cx, cz)) continue;
                if (count == cap) { cap = cap ? cap * 2 : 512; chunks = xrealloc(chunks, sizeof(CPos) * (size_t)cap); }
                chunks[count].cx = cx; chunks[count].cz = cz; count++;
            }
    }
    int spawned_total = 0;
    int sx = w->info.spawn_x, sy = w->info.spawn_y, sz = w->info.spawn_z;
    static const int cats[4] = {CAT_MONSTER, CAT_CREATURE, CAT_AMBIENT, CAT_WATER_CREATURE};
    static const int caps[4] = {70, 10, 15, 5};
    for (int ci = 0; ci < 4; ci++) {
        int cat = cats[ci];
        int peaceful_type = cat != CAT_MONSTER, animal = cat == CAT_CREATURE;
        if (!((!peaceful_type || peaceful) && (peaceful_type || hostile) && (!animal || animals))) continue;
        int existing = count_category(w, cat);
        int limit = caps[ci] * eligible_total / 289;
        if (existing > limit) continue;
        for (int c = 0; c < count; c++) {
            Chunk *ch = world_get_chunk_if_loaded(w, chunks[c].cx, chunks[c].cz);
            if (!ch) continue;
            int bx = chunks[c].cx * 16 + jr_next_int_n(&w->rand, 16);
            int bz = chunks[c].cz * 16 + jr_next_int_n(&w->rand, 16);
            int hgt = world_get_height(w, bx, bz) + 1;
            int k = (hgt + 15) / 16 * 16;
            int top = 0;
            for (int s = CHUNK_SECTIONS - 1; s >= 0; s--) if (ch->sections[s]) { top = s * 16; break; }
            int by = jr_next_int_n(&w->rand, k > 0 ? k : top + 16 - 1);
            if (blk_is_normal_cube(world_get_state(w, bx, by, bz))) continue;
            int spawned = 0;
            int done_chunk = 0;
            for (int k2 = 0; k2 < 3 && !done_chunk; k2++) {
                int x = bx, y = by, z = bz;
                const SpawnEntry *entry = NULL;
                SpawnGroupData group = {SGD_NONE, 0};   /* IEntityLivingData, one per pack */
                SpawnList list;
                int l3 = (int)ceil(math_random() * 4.0);
                for (int i4 = 0; i4 < l3; i4++) {
                    x += jr_next_int_n(&w->rand, 6) - jr_next_int_n(&w->rand, 6);
                    y += jr_next_int_n(&w->rand, 1) - jr_next_int_n(&w->rand, 1);
                    z += jr_next_int_n(&w->rand, 6) - jr_next_int_n(&w->rand, 6);
                    double fx = (double)x + 0.5, fz = (double)z + 0.5;
                    if (world_is_any_player_within(w, fx, (double)y, fz, 24.0)) continue;
                    double dsx = sx - fx, dsy = sy - (double)y, dsz = sz - fz;
                    if (dsx * dsx + dsy * dsy + dsz * dsz < 576.0) continue;
                    if (!entry) {
                        possible_creatures(w, cat, x, y, z, &list);
                        entry = weighted_pick(&list, &w->rand);
                        if (!entry) break;
                    }
                    SpawnList here;
                    possible_creatures(w, cat, x, y, z, &here);
                    if (!in_list(&here, entry)) continue;
                    const EntityType *t = entity_type_by_name(entry->name);
                    if (!t || !spawner_can_creature_type_spawn_at(entity_spawn_placement(t), w, x, y, z)) continue;
                    Entity *e = entity_create(w, t);
                    if (!e) break;
                    entity_set_location_and_angles(e, fx, (double)y, fz, jr_next_float(&w->rand) * 360.0f, 0.0f);
                    const EntityVT *vt = entity_vt(e);
                    if (vt->can_spawn_here(e) && vt->is_not_colliding(e)) {
                        entity_after_spawn_init_group(e, &group);
                        if (vt->is_not_colliding(e)) {
                            spawned++;
                            world_add_entity(w, e);
                        } else {
                            entity_free(e);
                            e = NULL;
                        }
                        int max = e ? vt->max_spawned_in_chunk(e) : 4;
                        if (spawned >= max) { done_chunk = 1; break; }
                    } else {
                        entity_free(e);
                    }
                    spawned_total += 0;
                }
            }
            spawned_total += spawned;
        }
    }
    free(chunks);
    return spawned_total;
}

void world_spawn_tick(World *w) {
    if (!w || w->is_remote) return;
    if (!gamerule_bool(w, "doMobSpawning", 1)) return;
    find_chunks_for_spawning(w, w->info.difficulty != 0, 1, w->info.total_time % 400 == 0);
}

/* WorldEntitySpawner.performWorldGenSpawning (called by chunk population with the generator's random) */
void entity_world_gen_spawning(World *w, int biome, int cx, int cz, JRandom *rand) {
    SpawnList list;
    biome_spawn_list(biome, CAT_CREATURE, &list);
    if (list.n == 0) return;
    int center_x = cx * 16 + 8, center_z = cz * 16 + 8, dx = 16, dz = 16;
    while (jr_next_float(rand) < biome_spawning_chance(biome)) {
        const SpawnEntry *entry = weighted_pick(&list, &w->rand);
        if (!entry) return;
        int count = entry->min + jr_next_int_n(rand, 1 + entry->max - entry->min);
        SpawnGroupData group = {SGD_NONE, 0};   /* IEntityLivingData, one per pack */
        int j = center_x + jr_next_int_n(rand, dx), k = center_z + jr_next_int_n(rand, dz);
        int l = j, i1 = k;
        for (int j1 = 0; j1 < count; j1++) {
            int placed = 0;
            for (int k1 = 0; !placed && k1 < 4; k1++) {
                int y = world_get_top_solid_or_liquid(w, j, k);
                if (spawner_can_creature_type_spawn_at(0, w, j, y, k)) {
                    const EntityType *t = entity_type_by_name(entry->name);
                    Entity *e = t ? entity_create(w, t) : NULL;
                    if (!e) continue;
                    entity_set_location_and_angles(e, (double)((float)j + 0.5f), (double)y, (double)((float)k + 0.5f), jr_next_float(rand) * 360.0f, 0.0f);
                    world_add_entity(w, e);
                    entity_after_spawn_init_group(e, &group);
                    placed = 1;
                }
                j += jr_next_int_n(rand, 5) - jr_next_int_n(rand, 5);
                for (k += jr_next_int_n(rand, 5) - jr_next_int_n(rand, 5); j < center_x || j >= center_x + dx || k < center_z || k >= center_z + dx;
                     k = i1 + jr_next_int_n(rand, 5) - jr_next_int_n(rand, 5))
                    j = l + jr_next_int_n(rand, 5) - jr_next_int_n(rand, 5);
            }
        }
    }
}

Entity *entity_spawn_structure_mob(World *w, const char *name, double x, double y, double z, int profession) {
    const EntityType *t = entity_type_by_name(name);
    if (!t || (t->flags & ETF_UNKNOWN)) return NULL;
    Entity *e = entity_create(w, t);
    if (!e) return NULL;
    entity_set_location_and_angles(e, x, y, z, 0.0f, 0.0f);
    entity_after_spawn_init(e);
    if (entity_is_type(e, "villager") && profession >= 0) villager_set_profession(e, profession);
    if (entity_is_type(e, "zombie_villager") && profession >= 0) {
        Nbt *tag = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(tag, TAG_INT, "Profession", profession);
        entity_vt(e)->read_nbt(e, tag);
        nbt_free(tag);
    }
    if (e->lv && (entity_is_type(e, "witch") || entity_is_type(e, "elder_guardian") || entity_is_type(e, "evocation_illager") ||
                  entity_is_type(e, "vindication_illager") || entity_is_type(e, "zombie_villager") || entity_is_type(e, "shulker")))
        living_enable_persistence(e);
    return world_add_entity(w, e);
}

/* ================================================================== MobSpawnerBaseLogic
 * Shared by TileEntityMobSpawner (tile_tick.c) and EntityMinecartMobSpawner (mobs_misc.c). The state lives in this
 * struct; readFromNBT / writeToNBT use exactly vanilla's tag names so both owners round-trip their compound. */

void mob_spawner_init(MobSpawnerLogic *s) {
    memset(s, 0, sizeof *s);
    s->spawn_delay = 20;
    s->min_delay = 200; s->max_delay = 800; s->spawn_count = 4;
    s->max_nearby = 6; s->activating_range = 16; s->spawn_range = 4;
    s->spawn_data = nbt_new(TAG_COMPOUND, "SpawnData");
    s->spawn_weight = 1;
}

void mob_spawner_free(MobSpawnerLogic *s) {
    nbt_free(s->spawn_data); s->spawn_data = NULL;
    nbt_free(s->potentials); s->potentials = NULL;
}

/* WeightedRandom.getRandomItem over SpawnPotentials ("Weight" + "Entity") */
static void spawner_pick_potential(MobSpawnerLogic *s, World *w) {
    if (!s->potentials || s->potentials->count <= 0) return;
    int total = 0;
    for (int i = 0; i < s->potentials->count; i++) {
        int weight = (int)nbt_int(s->potentials->children[i], "Weight", 1);
        total += weight > 0 ? weight : 0;
    }
    if (total <= 0) return;
    int r = jr_next_int_n(&w->rand, total);
    for (int i = 0; i < s->potentials->count; i++) {
        const Nbt *c = s->potentials->children[i];
        int weight = (int)nbt_int(c, "Weight", 1);
        if (weight <= 0) continue;
        r -= weight;
        if (r >= 0) continue;
        const Nbt *ent = nbt_get(c, "Entity");
        nbt_free(s->spawn_data);
        s->spawn_data = ent ? nbt_clone(ent) : nbt_new(TAG_COMPOUND, "SpawnData");
        free(s->spawn_data->name);
        s->spawn_data->name = xstrdup("SpawnData");
        s->spawn_weight = weight;
        return;
    }
}

void mob_spawner_read(MobSpawnerLogic *s, const Nbt *t, World *w) {
    s->spawn_delay = (int)(int16_t)nbt_int(t, "Delay", s->spawn_delay);
    nbt_free(s->potentials); s->potentials = NULL;
    const Nbt *sp = nbt_get(t, "SpawnPotentials");
    if (sp && sp->type == TAG_LIST) s->potentials = nbt_clone(sp);
    const Nbt *sd = nbt_get(t, "SpawnData");
    if (sd && sd->type == TAG_COMPOUND) {
        nbt_free(s->spawn_data);
        s->spawn_data = nbt_clone(sd);
        s->spawn_weight = 1;
    } else if (s->potentials && s->potentials->count) {
        spawner_pick_potential(s, w);
    }
    if (nbt_has(t, "MinSpawnDelay")) {
        s->min_delay = (int)(int16_t)nbt_int(t, "MinSpawnDelay", s->min_delay);
        s->max_delay = (int)(int16_t)nbt_int(t, "MaxSpawnDelay", s->max_delay);
        s->spawn_count = (int)(int16_t)nbt_int(t, "SpawnCount", s->spawn_count);
    }
    if (nbt_has(t, "MaxNearbyEntities")) {
        s->max_nearby = (int)(int16_t)nbt_int(t, "MaxNearbyEntities", s->max_nearby);
        s->activating_range = (int)(int16_t)nbt_int(t, "RequiredPlayerRange", s->activating_range);
    }
    if (nbt_has(t, "SpawnRange")) s->spawn_range = (int)(int16_t)nbt_int(t, "SpawnRange", s->spawn_range);
}

void mob_spawner_write(const MobSpawnerLogic *s, Nbt *t) {
    const char *id = s->spawn_data ? nbt_string(s->spawn_data, "id", NULL) : NULL;
    if (!id || !*id) return;   /* getEntityId() == null: nothing is written */
    nbt_set_int(t, TAG_SHORT, "Delay", s->spawn_delay);
    nbt_set_int(t, TAG_SHORT, "MinSpawnDelay", s->min_delay);
    nbt_set_int(t, TAG_SHORT, "MaxSpawnDelay", s->max_delay);
    nbt_set_int(t, TAG_SHORT, "SpawnCount", s->spawn_count);
    nbt_set_int(t, TAG_SHORT, "MaxNearbyEntities", s->max_nearby);
    nbt_set_int(t, TAG_SHORT, "RequiredPlayerRange", s->activating_range);
    nbt_set_int(t, TAG_SHORT, "SpawnRange", s->spawn_range);
    nbt_add(t, nbt_clone(s->spawn_data));
    if (s->potentials && s->potentials->count) {
        nbt_add(t, nbt_clone(s->potentials));
    } else {
        Nbt *list = nbt_list("SpawnPotentials", TAG_COMPOUND);
        Nbt *one = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(one, TAG_INT, "Weight", s->spawn_weight > 0 ? s->spawn_weight : 1);
        Nbt *ent = nbt_clone(s->spawn_data);
        free(ent->name); ent->name = xstrdup("Entity");
        nbt_add(one, ent);
        nbt_add(list, one);
        nbt_add(t, list);
    }
}

static void spawner_reset_timer(MobSpawnerLogic *s, World *w) {
    s->spawn_delay = s->max_delay <= s->min_delay ? s->min_delay : s->min_delay + jr_next_int_n(&w->rand, s->max_delay - s->min_delay);
    spawner_pick_potential(s, w);
}

void mob_spawner_update(MobSpawnerLogic *s, World *w, int bx, int by, int bz) {
    if (!world_is_any_player_within(w, bx + 0.5, by + 0.5, bz + 0.5, s->activating_range)) return;
    if (s->spawn_delay == -1) spawner_reset_timer(s, w);
    if (s->spawn_delay > 0) { s->spawn_delay--; return; }
    const char *id = s->spawn_data ? nbt_string(s->spawn_data, "id", NULL) : NULL;
    if (!id || !*id) return;
    const EntityType *type = entity_type_by_name(id);
    if (!type) return;
    /* the "SpawnData holds nothing but id" case gets onInitialSpawn (getSize() == 1) */
    int only_id = s->spawn_data->count == 1;
    int any = 0;
    const Nbt *pos = nbt_get(s->spawn_data, "Pos");
    int pn = pos && pos->type == TAG_LIST ? pos->count : 0;
    for (int i = 0; i < s->spawn_count; i++) {
        double x = pn >= 1 ? pos->children[0]->v.d : (double)bx + (jr_next_double(&w->rand) - jr_next_double(&w->rand)) * (double)s->spawn_range + 0.5;
        double y = pn >= 2 ? pos->children[1]->v.d : (double)(by + jr_next_int_n(&w->rand, 3) - 1);
        double z = pn >= 3 ? pos->children[2]->v.d : (double)bz + (jr_next_double(&w->rand) - jr_next_double(&w->rand)) * (double)s->spawn_range + 0.5;
        Entity *e = entity_create_from_nbt(w, s->spawn_data, 0);
        if (!e) return;
        entity_set_location_and_angles(e, x, y, z, jr_next_float(&w->rand) * 360.0f, 0.0f);
        /* getEntitiesWithinAABB(entity.getClass(), box.grow(spawnRange)).size() >= maxNearbyEntities */
        AABB box = aabb_grow(aabb(bx, by, bz, bx + 1, by + 1, bz + 1), s->spawn_range, s->spawn_range, s->spawn_range);
        Entity *list[64];
        int n = world_entities_in_aabb(w, NULL, box, NULL, NULL, list, 64), near = 0;
        for (int k = 0; k < n; k++) if (list[k]->type == type) near++;
        if (near >= s->max_nearby) { entity_free(e); spawner_reset_timer(s, w); return; }
        if (e->lv && e->lv->is_mob) {
            const EntityVT *vt = entity_vt(e);
            if (!vt->can_spawn_here(e) || !vt->is_not_colliding(e)) { entity_free(e); continue; }
            if (only_id) vt->on_initial_spawn(e, difficulty_clamped_at(w, (int)e->posX, (int)e->posY, (int)e->posZ));
        }
        world_add_entity(w, e);
        world_play_event(w, NULL, 2004, bx, by, bz, 0);
        if (e->lv) living_spawn_explosion_particles(e);
        any = 1;
    }
    if (any) spawner_reset_timer(s, w);
}
