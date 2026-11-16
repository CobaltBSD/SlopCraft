/* block_patterns.c - BlockPattern / FactoryBlockPattern matching (any forwards/up orientation) and the patterns that
 * build mobs: BlockPumpkin.trySpawnGolem (snow golem, iron golem) and BlockSkull.checkWitherSpawn, plus the End
 * portal ring (BlockEndPortalFrame.getOrCreatePortalShape, used by ItemEnderEye.onItemUse). */
#include "blocks_internal.h"
#include "entity.h"
#include "events.h"
#include "util.h"
#include "advancements.h"   /* advancements hooks */

int tile_skull_type(World *w, int x, int y, int z);     /* tileentity.c: -1 if no tile */

/* pattern cell predicates */
enum { P_PUMPKIN = '^', P_BODY = '#', P_AIR = '~' };

typedef struct {
    const char *rows[5];      /* one aisle (depth 1): rows top to bottom, each palm-length characters */
    int width, height;
    int body_id;              /* block id matched by '#' */
    int wither;               /* '^' = wither skeleton skull tile instead of pumpkin */
    int portal;               /* End portal ring: 'v' '^' '>' '<' = frame with an eye facing N / S / W / E, '.' any */
} Pattern;

typedef struct { int x, y, z; int forwards, up; } PatternMatch;

static void facing_vec(int f, int v[3]) { v[0] = FACE_DX[f]; v[1] = FACE_DY[f]; v[2] = FACE_DZ[f]; }

/* BlockPattern.translateOffset(pos, forwards, up, palm, thumb, finger) */
static void translate(const PatternMatch *m, int palm, int thumb, int finger, int out[3]) {
    int fw[3], up[3], cr[3];
    facing_vec(m->forwards, fw);
    facing_vec(m->up, up);
    cr[0] = fw[1] * up[2] - fw[2] * up[1];
    cr[1] = fw[2] * up[0] - fw[0] * up[2];
    cr[2] = fw[0] * up[1] - fw[1] * up[0];
    int base[3] = {m->x, m->y, m->z};
    for (int i = 0; i < 3; i++) out[i] = base[i] + up[i] * -thumb + cr[i] * palm + fw[i] * finger;
}

/* BlockWorldState.getBlockState of BlockPattern.createLoadingCache(world, false): null where the block is not loaded
 * (World.isBlockLoaded: y outside 0..255 or the chunk missing), and every predicate but "anything" ('.' / ' ', which
 * is Predicates.alwaysTrue) fails on null - an unloaded cell is not air */
static int cell_matches(const Pattern *p, World *w, char c, int x, int y, int z) {
    int any = p->portal ? c == '.' : !(c == P_PUMPKIN || c == P_BODY || c == P_AIR);
    if (any) return 1;
    if (y < 0 || y >= 256 || !world_get_chunk_if_loaded(w, x >> 4, z >> 4)) return 0;
    BState s = world_get_state(w, x, y, z);
    int id = BS_ID(s);
    if (p->portal) {
        /* BlockStateMatcher.forBlock(END_PORTAL_FRAME).where(EYE, true).where(FACING, <absolute facing>) */
        Facing want;
        switch (c) {
        case 'v': want = FACE_NORTH; break;
        case '^': want = FACE_SOUTH; break;
        case '>': want = FACE_WEST; break;
        case '<': want = FACE_EAST; break;
        default: return 1;   /* '.' (vanilla '?') = BlockStateMatcher.ANY */
        }
        int legacy_id, meta = block_state_to_legacy(s, &legacy_id);   /* eye = meta & 4, facing = horizontal index */
        return id == 120 && (meta & 4) && HORIZONTAL[meta & 3] == want;
    }
    switch (c) {
    case P_PUMPKIN:
        if (p->wither) return id == ID_SKULL && tile_skull_type(w, x, y, z) == 1;
        return id == ID_PUMPKIN || id == ID_LIT_PUMPKIN;
    case P_BODY: return id == p->body_id;
    case P_AIR: return bs_block(s)->material == &MAT_AIR;
    default: return 1;
    }
}

/* BlockPattern.match: every position in the n^3 box from pos in BlockPos.getAllInBox order (x fastest, then y,
 * then z) and every forwards/up pair (EnumFacing order) */
static int pattern_match(const Pattern *p, World *w, int x, int y, int z, PatternMatch *out) {
    int n = p->width > p->height ? p->width : p->height;
    for (int bz = z; bz < z + n; bz++)
        for (int by = y; by < y + n; by++)
            for (int bx = x; bx < x + n; bx++)
                for (int f = 0; f < 6; f++)
                    for (int u = 0; u < 6; u++) {
                        if (u == f || u == (int)FACE_OPPOSITE[f]) continue;
                        PatternMatch m = {bx, by, bz, f, u};
                        int ok = 1;
                        for (int i = 0; i < p->width && ok; i++)
                            for (int j = 0; j < p->height && ok; j++) {
                                int pos[3];
                                translate(&m, i, j, 0, pos);
                                ok = cell_matches(p, w, p->rows[j][i], pos[0], pos[1], pos[2]);
                            }
                        if (ok) { *out = m; return 1; }
                    }
    return 0;
}

static void clear_pattern(const Pattern *p, World *w, const PatternMatch *m) {
    for (int i = 0; i < p->width; i++)
        for (int j = 0; j < p->height; j++) {
            int pos[3];
            translate(m, i, j, 0, pos);
            world_set_state(w, pos[0], pos[1], pos[2], BS_AIR, 2);
        }
}

static void notify_pattern(const Pattern *p, World *w, const PatternMatch *m) {
    const Block *air = bs_block(BS_AIR);
    for (int i = 0; i < p->width; i++)
        for (int j = 0; j < p->height; j++) {
            int pos[3];
            translate(m, i, j, 0, pos);
            world_notify_neighbors(w, pos[0], pos[1], pos[2], air, 0);
        }
}

static const Pattern SNOWMAN = {{"^", "#", "#"}, 1, 3, ID_SNOW, 0, 0};
static const Pattern GOLEM = {{"~^~", "###", "~#~"}, 3, 3, 42 /* iron_block */, 0, 0};
static const Pattern WITHER = {{"^^^", "###", "~#~"}, 3, 3, ID_SOUL_SAND, 1, 0};
/* the base patterns of canDispenserPlace: ' ' matches anything (FactoryBlockPattern's default symbol) */
static const Pattern SNOWMAN_BASE = {{" ", "#", "#"}, 1, 3, ID_SNOW, 0, 0};
static const Pattern GOLEM_BASE = {{"~ ~", "###", "~#~"}, 3, 3, 42, 0, 0};
static const Pattern WITHER_BASE = {{"   ", "###", "~#~"}, 3, 3, ID_SOUL_SAND, 0, 0};

/* BlockPumpkin.canDispenserPlace: a snow golem or iron golem base (without the head) matches at pos */
int block_pumpkin_can_dispenser_place(World *w, int x, int y, int z) {
    PatternMatch m;
    return pattern_match(&SNOWMAN_BASE, w, x, y, z, &m) || pattern_match(&GOLEM_BASE, w, x, y, z, &m);
}
/* BlockSkull.canDispenserPlace: a wither skeleton skull at y >= 2, not peaceful, and the wither base (soul sand T
 * with air corners, the skull row anything) matches at pos */
int block_skull_can_dispenser_place(World *w, int x, int y, int z, int skull_meta) {
    PatternMatch m;
    if (skull_meta != 1 || y < 2 || w->info.difficulty == 0 || w->is_remote) return 0;
    return pattern_match(&WITHER_BASE, w, x, y, z, &m);
}

/* BlockEndPortalFrame.getOrCreatePortalShape: the facings are absolute, so the only horizontal fit of a ring whose
 * frames all face its centre is forwards = DOWN, up = SOUTH (the 'v' row is the south side, '>' the east side). */
static const Pattern END_PORTAL = {{".vvv.", ">...<", ">...<", ">...<", ".^^^."}, 5, 5, 0, 0, 1};   /* "?" in vanilla */

/* ItemEnderEye.onItemUse after the eye is inserted: match the ring from the clicked frame and fill the 3x3 at
 * getFrontTopLeft().add(-3, 0, -3) with End portal (flag 2), then broadcast event 1038 at its centre. Like vanilla,
 * the fill is anchored on the matched origin whatever the orientation, so odd rotated fits misplace it. */
int block_end_portal_try_create(World *w, int x, int y, int z) {
    PatternMatch m;
    const Block *portal = block_by_id(119);
    if (portal->id != 119 || !pattern_match(&END_PORTAL, w, x, y, z, &m)) return 0;
    int bx = m.x - 3, by = m.y, bz = m.z - 3;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) world_set_state(w, bx + i, by, bz + j, portal->default_state, 2);
    world_play_event(w, NULL, 1038, bx + 1, by, bz + 1, 0);
    return 1;
}

/* new EntitySnowman / EntityIronGolem / EntityWither(world) and setLocationAndAngles: no random yaw and no
 * onInitialSpawn, unlike a spawn egg or /summon (no follow-range bonus, never left-handed) */
static Entity *pattern_entity(World *w, const char *name, double x, double y, double z, float yaw) {
    const EntityType *t = entity_type_by_name(name);
    Entity *e = t && !(t->flags & ETF_UNKNOWN) ? entity_create(w, t) : NULL;
    if (e) entity_set_location_and_angles(e, x, y, z, yaw, 0.0f);
    return e;
}

/* BlockPumpkin.onBlockAdded -> trySpawnGolem */
void block_pumpkin_try_spawn_golem(World *w, int x, int y, int z) {
    if (w->is_remote) return;
    PatternMatch m;
    int pos[3];
    if (pattern_match(&SNOWMAN, w, x, y, z, &m)) {
        clear_pattern(&SNOWMAN, w, &m);
        translate(&m, 0, 2, 0, pos);
        Entity *e = pattern_entity(w, "snowman", pos[0] + 0.5, pos[1] + 0.05, pos[2] + 0.5, 0.0f);
        if (e) world_add_entity(w, e);
        if (e) adv_on_summoned(e, 5.0);   /* advancements: summoned_entity */
        for (int i = 0; i < 120; i++) {
            double rv0 = jr_next_double(&w->rand);
            double rv1 = jr_next_double(&w->rand);
            double rv2 = jr_next_double(&w->rand);
            world_spawn_particle(w, PT_SNOW_SHOVEL, pos[0] + rv0, pos[1] + rv1 * 2.5,
                                 pos[2] + rv2, 0, 0, 0, 0);
        }
        notify_pattern(&SNOWMAN, w, &m);
        return;
    }
    if (pattern_match(&GOLEM, w, x, y, z, &m)) {
        clear_pattern(&GOLEM, w, &m);
        translate(&m, 1, 2, 0, pos);
        Entity *e = pattern_entity(w, "villager_golem", pos[0] + 0.5, pos[1] + 0.05, pos[2] + 0.5, 0.0f);
        if (e) {
            entity_set_int(e, "iron_golem.player_created", 1);   /* setPlayerCreated(true) */
            world_add_entity(w, e);
            adv_on_summoned(e, 5.0);   /* advancements: summoned_entity */
        }
        for (int i = 0; i < 120; i++) {
            double rv0 = jr_next_double(&w->rand);
            double rv1 = jr_next_double(&w->rand);
            double rv2 = jr_next_double(&w->rand);
            world_spawn_particle(w, PT_SNOWBALL, pos[0] + rv0, pos[1] + rv1 * 3.9,
                                 pos[2] + rv2, 0, 0, 0, 0);
        }
        notify_pattern(&GOLEM, w, &m);
    }
}

void wither_ignite(Entity *e);

/* BlockSkull.checkWitherSpawn (called after a skull tile entity gets its type from the item) */
void block_skull_check_wither_spawn(World *w, int x, int y, int z) {
    if (w->is_remote || y < 2 || w->info.difficulty == 0 || tile_skull_type(w, x, y, z) != 1) return;
    PatternMatch m;
    if (!pattern_match(&WITHER, w, x, y, z, &m)) return;
    int pos[3];
    for (int i = 0; i < 3; i++) {   /* skulls become NODROP before removal */
        translate(&m, i, 0, 0, pos);
        BState s = world_get_state(w, pos[0], pos[1], pos[2]);
        world_set_state(w, pos[0], pos[1], pos[2], bs_with(s, &PROP_NODROP, 1), 2);
    }
    clear_pattern(&WITHER, w, &m);
    int head[3];
    translate(&m, 1, 0, 0, head);
    translate(&m, 1, 2, 0, pos);
    float yaw = (m.forwards == FACE_WEST || m.forwards == FACE_EAST) ? 0.0f : 90.0f;
    Entity *e = pattern_entity(w, "wither", pos[0] + 0.5, pos[1] + 0.55, pos[2] + 0.5, yaw);
    if (e) {
        e->renderYawOffset = yaw;
        wither_ignite(e);
        adv_on_summoned(e, 50.0);   /* advancements: summoned_entity, before spawnEntity */
        world_add_entity(w, e);
    }
    for (int i = 0; i < 120; i++) {
        double rv0 = jr_next_double(&w->rand);
        double rv1 = jr_next_double(&w->rand);
        double rv2 = jr_next_double(&w->rand);
        world_spawn_particle(w, PT_SNOWBALL, head[0] + rv0, head[1] - 2 + rv1 * 3.9,
                             head[2] + rv2, 0, 0, 0, 0);
    }
    notify_pattern(&WITHER, w, &m);
}
