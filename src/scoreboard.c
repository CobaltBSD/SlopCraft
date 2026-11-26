/* scoreboard.c - net.minecraft.scoreboard for the integrated server (see scoreboard.h):
 *   1. java.util.HashMap iteration order and String helpers
 *   2. IScoreCriteria, TextFormatting, Team.EnumVisible / CollisionRule
 *   3. Scoreboard / ServerScoreboard state: objectives, scores, display slots, teams
 *   4. ScoreboardSaveData (<world>/data/scoreboard.dat)
 *   5. entities: getTeam, isOnSameTeam, canAttackPlayer, collision rule, display names, death messages
 *   6. criteria hooks (EntityPlayerMP.onUpdateEntity / onDeath / awardKillScore / addStat / takeStat,
 *      Scoreboard.removeEntity, EntityLivingBase "Team")
 *   7. the client mirror in g_net (ServerScoreboard's packets) and the client-side team queries used for rendering */
#include "scoreboard.h"
#include "entity_internal.h"
#include "stats.h"
#include "net.h"
#include "server.h"
#include <limits.h>

#define SECT "\xC2\xA7"

/* ================================================================== 1. HashMap order, Java strings */

/* String.hashCode over the UTF-16 code units of a UTF-8 string */
static int32_t jhash(const char *s) {
    uint32_t h = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t cp = *p++;
        if (cp >= 0xF0 && p[0] && p[1] && p[2]) { cp = (cp & 7) << 18 | (uint32_t)(p[0] & 63) << 12 | (uint32_t)(p[1] & 63) << 6 | (p[2] & 63); p += 3; }
        else if (cp >= 0xE0 && p[0] && p[1]) { cp = (cp & 15) << 12 | (uint32_t)(p[0] & 63) << 6 | (p[1] & 63); p += 2; }
        else if (cp >= 0xC0 && p[0]) { cp = (cp & 31) << 6 | (p[0] & 63); p += 1; }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            h = 31 * h + (0xD800 + (cp >> 10));
            h = 31 * h + (0xDC00 + (cp & 0x3FF));
        } else h = 31 * h + cp;
    }
    return (int32_t)h;
}

/* String.length(): UTF-16 code units */
static int jlen(const char *s) {
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p & 0xC0) == 0x80) continue;
        n += *p >= 0xF0 ? 2 : 1;
    }
    return n;
}

/* s.substring(0, n) for a string longer than n units (a split surrogate pair is dropped) */
static char *jtrunc(const char *s, int n) {
    const unsigned char *p = (const unsigned char *)s;
    int units = 0;
    while (*p) {
        int w = *p >= 0xF0 ? 2 : 1, len = *p >= 0xF0 ? 4 : *p >= 0xE0 ? 3 : *p >= 0xC0 ? 2 : 1;
        if (units + w > n) break;
        units += w;
        p += len;
    }
    size_t k = (size_t)(p - (const unsigned char *)s);
    char *r = xmalloc(k + 1);
    memcpy(r, s, k);
    r[k] = 0;
    return r;
}

/* HashMap.hash + bucket index */
static unsigned jbucket(int32_t h, int cap) {
    uint32_t u = (uint32_t)h;
    u ^= u >> 16;
    return u & (unsigned)(cap - 1);
}
/* HashMap.putVal of a new key: the table is 16 buckets on first use and doubles past 3/4 load; it never shrinks */
static void jgrow(int *cap, int *size) {
    if (!*cap) *cap = 16;
    if (++*size > *cap / 4 * 3) *cap *= 2;
}

typedef struct { int32_t hash; unsigned seq; int idx; } JKey;
static int g_jcap;
static int jkey_cmp(const void *a, const void *b) {
    const JKey *x = a, *y = b;
    unsigned bx = jbucket(x->hash, g_jcap), by = jbucket(y->hash, g_jcap);
    if (bx != by) return bx < by ? -1 : 1;
    return x->seq < y->seq ? -1 : x->seq > y->seq;
}
/* iteration order: bucket index, then insertion order inside the bucket (resizes keep the relative order) */
static void jsort(JKey *k, int n, int cap) {
    g_jcap = cap > 0 ? cap : 16;
    if (n > 1) qsort(k, (size_t)n, sizeof *k, jkey_cmp);
}
/* order of a fixed set of keys put into a fresh HashMap in array order */
static int jorder_fixed(const char *const *keys, int n, const char **out) {
    JKey k[64];
    int cap = 0, size = 0;
    for (int i = 0; i < n && i < 64; i++) { k[i].hash = jhash(keys[i]); k[i].seq = (unsigned)i; k[i].idx = i; jgrow(&cap, &size); }
    jsort(k, n, cap);
    for (int i = 0; i < n; i++) out[i] = keys[k[i].idx];
    return n;
}

/* ================================================================== 2. criteria, formatting, enums */

/* TextFormatting: friendly name, code, colour index (-1 none), fancy styling */
static const struct { const char *name; char code; int fancy; } TF[22] = {
    {"black", '0', 0}, {"dark_blue", '1', 0}, {"dark_green", '2', 0}, {"dark_aqua", '3', 0}, {"dark_red", '4', 0},
    {"dark_purple", '5', 0}, {"gold", '6', 0}, {"gray", '7', 0}, {"dark_gray", '8', 0}, {"blue", '9', 0}, {"green", 'a', 0},
    {"aqua", 'b', 0}, {"red", 'c', 0}, {"light_purple", 'd', 0}, {"yellow", 'e', 0}, {"white", 'f', 0},
    {"obfuscated", 'k', 1}, {"bold", 'l', 1}, {"strikethrough", 'm', 1}, {"underline", 'n', 1}, {"italic", 'o', 1},
    {"reset", 'r', 0}};

/* TextFormatting.lowercaseAlpha: lower case, only a-z kept */
static void lowercase_alpha(const char *s, char *out, size_t n) {
    size_t k = 0;
    for (; *s && k + 1 < n; s++) {
        int c = (unsigned char)*s;
        if (c >= 'A' && c <= 'Z') c += 32;
        if (c >= 'a' && c <= 'z') out[k++] = (char)c;
    }
    out[k] = 0;
}
int sb_formatting_by_name(const char *s) {
    if (!s) return -1;
    char a[64], b[64];
    lowercase_alpha(s, a, sizeof a);
    for (int i = 0; i < 22; i++) {
        lowercase_alpha(TF[i].name, b, sizeof b);
        if (!strcmp(a, b)) return i;
    }
    return -1;
}
const char *sb_formatting_name(int f) { return f >= 0 && f < 22 ? TF[f].name : "reset"; }
int sb_formatting_fancy(int f) { return f >= 0 && f < 22 && TF[f].fancy; }
char sb_formatting_code(int f) { return f >= 0 && f < 22 ? TF[f].code : 'r'; }
int sb_valid_colors(const char **out) {
    int n = 0;
    for (int i = 0; i < 22; i++) if (!TF[i].fancy) out[n++] = TF[i].name;   /* colours, then reset */
    return n;
}

static const char *const VIS_NAMES[4] = {"always", "never", "hideForOtherTeams", "hideForOwnTeam"};
static const char *const COLL_NAMES[4] = {"always", "never", "pushOtherTeams", "pushOwnTeam"};
const char *sb_visibility_name(int v) { return v >= 0 && v < 4 ? VIS_NAMES[v] : VIS_NAMES[0]; }
const char *sb_collision_name(int v) { return v >= 0 && v < 4 ? COLL_NAMES[v] : COLL_NAMES[0]; }
int sb_visibility_by_name(const char *s) { for (int i = 0; s && i < 4; i++) if (!strcmp(VIS_NAMES[i], s)) return i; return -1; }
int sb_collision_by_name(const char *s) { for (int i = 0; s && i < 4; i++) if (!strcmp(COLL_NAMES[i], s)) return i; return -1; }
int sb_visibility_names(const char **out) { return jorder_fixed(VIS_NAMES, 4, out); }
int sb_collision_names(const char **out) { return jorder_fixed(COLL_NAMES, 4, out); }

/* IScoreCriteria.INSTANCES: the fixed criteria (interface initialisation order), then every stat */
enum { CR_DUMMY, CR_TRIGGER, CR_DEATHS, CR_PLAYER_KILLS, CR_TOTAL_KILLS, CR_HEALTH, CR_FOOD, CR_AIR, CR_ARMOR, CR_XP,
       CR_LEVEL, CR_TEAMKILL, CR_KILLED_BY_TEAM = CR_TEAMKILL + 16, CR_FIXED = CR_KILLED_BY_TEAM + 16 };
static struct {
    char **names;
    int count, cap, jcap, jsize;
    StrMap index;          /* name -> index + 1 */
    const char **ordered;  /* HashMap key order */
    int built;
} CR;

static void cr_add(void *ctx, const char *name) {
    (void)ctx;
    if (strmap_get(&CR.index, name)) return;     /* INSTANCES.put of an existing key keeps its position */
    if (CR.count == CR.cap) { CR.cap = CR.cap ? CR.cap * 2 : 1024; CR.names = xrealloc(CR.names, sizeof(char *) * (size_t)CR.cap); }
    CR.names[CR.count++] = xstrdup(name);
    strmap_put(&CR.index, name, (void *)(intptr_t)CR.count);
    jgrow(&CR.jcap, &CR.jsize);
}
static void cr_build(void) {
    if (CR.built) return;
    CR.built = 1;
    static const char *const FIXED[] = {"dummy", "trigger", "deathCount", "playerKillCount", "totalKillCount", "health",
                                        "food", "air", "armor", "xp", "level"};
    for (int i = 0; i < 11; i++) cr_add(NULL, FIXED[i]);
    char b[64];
    for (int i = 0; i < 16; i++) { snprintf(b, sizeof b, "teamkill.%s", TF[i].name); cr_add(NULL, b); }
    for (int i = 0; i < 16; i++) { snprintf(b, sizeof b, "killedByTeam.%s", TF[i].name); cr_add(NULL, b); }
    stats_each_criteria(cr_add, NULL);
}
int sb_criteria_find(const char *name) {
    cr_build();
    intptr_t i = name ? (intptr_t)strmap_get(&CR.index, name) : 0;
    return i ? (int)i - 1 : -1;
}
const char *sb_criteria_name(int c) { cr_build(); return c >= 0 && c < CR.count ? CR.names[c] : "dummy"; }
/* ScoreCriteriaHealth / ScoreCriteriaReadOnly */
int sb_criteria_read_only(int c) { return c >= CR_HEALTH && c <= CR_LEVEL; }
int sb_criteria_is_trigger(int c) { return c == CR_TRIGGER; }
static int criteria_render(int c) { return c == CR_HEALTH ? SB_HEARTS : SB_INTEGER; }
int sb_criteria_names(const char ***out) {
    cr_build();
    if (!CR.ordered) {
        JKey *k = xmalloc(sizeof(JKey) * (size_t)CR.count);
        for (int i = 0; i < CR.count; i++) { k[i].hash = jhash(CR.names[i]); k[i].seq = (unsigned)i; k[i].idx = i; }
        jsort(k, CR.count, CR.jcap);
        CR.ordered = xmalloc(sizeof(char *) * (size_t)CR.count);
        for (int i = 0; i < CR.count; i++) CR.ordered[i] = CR.names[k[i].idx];
        free(k);
    }
    *out = CR.ordered;
    return CR.count;
}

/* ================================================================== 3. Scoreboard state */

typedef struct SbEntry {
    char *name;
    int32_t hash;
    unsigned seq;
    SbScore **v;           /* Map<ScoreObjective, Score>: kept in insertion order */
    int n, cap;
} SbEntry;

static struct {
    int loaded;
    char dir[1100];
    int dirty;             /* WorldSavedData.isDirty */
    int client_dirty;      /* the mirror in g_net needs a refill */
    SbObjective **objs; int nobj, capobj, jcap_obj, jsize_obj; unsigned seq_obj;
    SbEntry **ents; int nent, capent, jcap_ent, jsize_ent; unsigned seq_ent;
    SbTeam **teams; int nteam, capteam, jcap_team, jsize_team; unsigned seq_team;
    SbObjective *slots[SB_SLOTS];
    int members_total;
    int mirror_used;       /* the mirror currently holds single player data */
} S;

static void load(void);
static void save_now(void);
static void clear_all(void);

/* The scoreboard belongs to whoever owns the save: the server's overworld when one runs (which, once single
 * player goes through the loopback, is always - and net_active() is then true for the client half of the same
 * process, which is why that test only applies when no server runs), the client's own world otherwise. */
static int live(void) {
    World *w = server_overworld();
    if (!w) {
        w = g_game.world;
        if (net_active()) return 0;
    }
    if (!w || w->is_remote) return 0;
    if (!S.loaded || strcmp(S.dir, w->dir)) {
        /* save_now and load both walk the scoreboard, and every walk starts by asking live() again: without this
         * the "the world changed under us" branch would call itself until the stack ran out */
        static int switching;
        if (switching) return S.loaded;
        switching = 1;
        if (S.loaded) { save_now(); clear_all(); }
        S.loaded = 1;
        snprintf(S.dir, sizeof S.dir, "%s", w->dir);
        load();
        S.client_dirty = 1;
        switching = 0;
    }
    return 1;
}
int sb_active(void) { return live(); }

const char *sb_player_name(void) { return g_net.username[0] ? g_net.username : "Player"; }

static void mark(void) { S.dirty = 1; S.client_dirty = 1; }

/* ServerScoreboard's packets, for a server layer (sb_set_listener) */
static SbListener g_listener;
void sb_set_listener(const SbListener *l) { if (l) g_listener = *l; else memset(&g_listener, 0, sizeof g_listener); }
static void ev_objective(const SbObjective *o, int mode) { if (g_listener.objective) g_listener.objective(g_listener.ctx, o, mode); }
static void ev_score(const char *entry, const SbObjective *o, const SbScore *sc) { if (g_listener.score) g_listener.score(g_listener.ctx, entry, o, sc); }
static void ev_display(int slot, const SbObjective *o) { if (g_listener.display) g_listener.display(g_listener.ctx, slot, o); }
static void ev_team(const SbTeam *t, int mode, const char *entry) { if (g_listener.team) g_listener.team(g_listener.ctx, t, mode, entry); }

SbObjective *sb_objective(const char *name) {
    if (!name || !live()) return NULL;
    for (int i = 0; i < S.nobj; i++) if (!strcmp(S.objs[i]->name, name)) return S.objs[i];
    return NULL;
}

/* Scoreboard.addScoreObjective (+ ServerScoreboard.onScoreObjectiveAdded) */
SbObjective *sb_add_objective(const char *name, int criteria) {
    if (!live() || !name || jlen(name) > 16 || sb_objective(name) || criteria < 0) return NULL;
    SbObjective *o = xcalloc(1, sizeof *o);
    o->name = xstrdup(name);
    o->display = xstrdup(name);
    o->criteria = criteria;
    o->render = criteria_render(criteria);
    o->seq = S.seq_obj++;
    if (S.nobj == S.capobj) { S.capobj = S.capobj ? S.capobj * 2 : 16; S.objs = xrealloc(S.objs, sizeof(SbObjective *) * (size_t)S.capobj); }
    S.objs[S.nobj++] = o;
    jgrow(&S.jcap_obj, &S.jsize_obj);
    mark();
    return o;
}
/* ScoreObjective.setDisplayName / setRenderType -> onObjectiveDisplayNameChanged */
void sb_objective_set_display(SbObjective *o, const char *display) {
    if (!o) return;
    free(o->display);
    o->display = xstrdup(display ? display : "");
    if (o->added) ev_objective(o, 2);
    mark();
}
void sb_objective_set_render(SbObjective *o, int render) { if (o) { o->render = render; if (o->added) ev_objective(o, 2); mark(); } }

static int by_seq_objs(SbObjective **out, int max) {
    JKey *k = xmalloc(sizeof(JKey) * (size_t)(S.nobj ? S.nobj : 1));
    for (int i = 0; i < S.nobj; i++) { k[i].hash = jhash(S.objs[i]->name); k[i].seq = S.objs[i]->seq; k[i].idx = i; }
    jsort(k, S.nobj, S.jcap_obj);
    int n = 0;
    for (int i = 0; i < S.nobj && n < max; i++) out[n++] = S.objs[k[i].idx];
    free(k);
    return n;
}
int sb_objectives(SbObjective **out, int max) { return live() ? by_seq_objs(out, max) : 0; }

static int slot_count(const SbObjective *o) {
    int n = 0;
    for (int i = 0; i < SB_SLOTS; i++) n += S.slots[i] == o;
    return n;
}
/* ServerScoreboard.addObjective / sendDisplaySlotRemovalPackets: the client learns every score of a displayed
 * objective (getCreatePackets) and forgets them when it is shown nowhere */
static void client_add(SbObjective *o) {
    o->added = 1;
    for (int i = 0; i < S.nent; i++)
        for (int k = 0; k < S.ents[i]->n; k++) if (S.ents[i]->v[k]->obj == o) S.ents[i]->v[k]->client_known = 1;
    if (!g_listener.objective && !g_listener.display && !g_listener.score) return;
    /* getCreatePackets: the objective, its display slots, its sorted scores */
    ev_objective(o, 0);
    for (int i = 0; i < SB_SLOTS; i++) if (S.slots[i] == o) ev_display(i, o);
    SbScore **sc = xmalloc(sizeof(SbScore *) * (size_t)(S.nent ? S.nent : 1));
    int n = sb_sorted_scores(o, sc, S.nent);
    for (int i = 0; i < n; i++) ev_score(sc[i]->entry, o, sc[i]);
    free(sc);
}
static void client_remove(SbObjective *o) {
    ev_objective(o, 1);                        /* getDestroyPackets (no slot shows it any more) */
    o->added = 0;
    for (int i = 0; i < S.nent; i++)
        for (int k = 0; k < S.ents[i]->n; k++) if (S.ents[i]->v[k]->obj == o) S.ents[i]->v[k]->client_known = 0;
}

/* ServerScoreboard.setObjectiveInDisplaySlot */
void sb_set_display_slot(int slot, SbObjective *o) {
    if (!live() || slot < 0 || slot >= SB_SLOTS) return;
    SbObjective *old = S.slots[slot];
    S.slots[slot] = o;
    if (old != o && old) {
        if (slot_count(old) > 0) ev_display(slot, o);
        else client_remove(old);
    }
    if (o) {
        if (o->added) ev_display(slot, o);
        else client_add(o);
    }
    mark();
}
SbObjective *sb_display_slot(int slot) { return live() && slot >= 0 && slot < SB_SLOTS ? S.slots[slot] : NULL; }

int sb_slot_number(const char *s) {
    if (!s) return -1;
    char low[32];
    size_t k = 0;
    for (; s[k] && k + 1 < sizeof low; k++) low[k] = (char)(s[k] >= 'A' && s[k] <= 'Z' ? s[k] + 32 : s[k]);
    low[k] = 0;
    if (!strcmp(low, "list")) return 0;
    if (!strcmp(low, "sidebar")) return 1;
    if (!strcmp(low, "belowname")) return 2;
    if (!strncmp(s, "sidebar.team.", 13)) {
        int f = sb_formatting_by_name(s + 13);
        if (f >= 0 && f < 16) return f + 3;
    }
    return -1;
}
const char *sb_slot_name(int slot) {
    static SC_THREAD_LOCAL char buf[64];
    if (slot == 0) return "list";
    if (slot == 1) return "sidebar";
    if (slot == 2) return "belowName";
    if (slot >= 3 && slot <= 18) { snprintf(buf, sizeof buf, "sidebar.team.%s", TF[slot - 3].name); return buf; }
    return NULL;
}
int sb_slot_names(const char **out) {
    static SC_THREAD_LOCAL char names[16][48];   /* commands' tab completion runs on the server thread and the client's */
    out[0] = "list"; out[1] = "sidebar"; out[2] = "belowName";
    for (int i = 0; i < 16; i++) { snprintf(names[i], sizeof names[i], "sidebar.team.%s", TF[i].name); out[3 + i] = names[i]; }
    return SB_SLOTS;
}

static SbEntry *entry_find(const char *name) {
    int32_t h = jhash(name);
    for (int i = 0; i < S.nent; i++) if (S.ents[i]->hash == h && !strcmp(S.ents[i]->name, name)) return S.ents[i];
    return NULL;
}
static SbEntry *entry_get(const char *name) {
    SbEntry *e = entry_find(name);
    if (e) return e;
    e = xcalloc(1, sizeof *e);
    e->name = xstrdup(name);
    e->hash = jhash(name);
    e->seq = S.seq_ent++;
    if (S.nent == S.capent) { S.capent = S.capent ? S.capent * 2 : 32; S.ents = xrealloc(S.ents, sizeof(SbEntry *) * (size_t)S.capent); }
    S.ents[S.nent++] = e;
    jgrow(&S.jcap_ent, &S.jsize_ent);
    return e;
}
static void entry_free(SbEntry *e) {
    for (int k = 0; k < e->n; k++) free(e->v[k]);
    free(e->v);
    free(e->name);
    free(e);
}
static void entry_drop(SbEntry *e) {
    for (int i = 0; i < S.nent; i++)
        if (S.ents[i] == e) { memmove(S.ents + i, S.ents + i + 1, sizeof(SbEntry *) * (size_t)(S.nent - i - 1)); S.nent--; break; }
    S.jsize_ent--;
    entry_free(e);
}
static SbScore *entry_score(SbEntry *e, const SbObjective *o) {
    for (int k = 0; k < e->n; k++) if (e->v[k]->obj == o) return e->v[k];
    return NULL;
}

int sb_has_score(const char *entry, const SbObjective *o) {
    if (!entry || !o || !live()) return 0;
    SbEntry *e = entry_find(entry);
    return e && entry_score(e, o);
}
/* Scoreboard.getOrCreateScore (a new Score has forceUpdate set and is not broadcast yet) */
SbScore *sb_score(const char *entry, SbObjective *o) {
    if (!entry || !o || !live()) return NULL;
    SbEntry *e = entry_get(entry);
    SbScore *s = entry_score(e, o);
    if (s) return s;
    s = xcalloc(1, sizeof *s);
    s->obj = o;
    s->entry = e->name;
    s->force_update = 1;
    if (e->n == e->cap) { e->cap = e->cap ? e->cap * 2 : 4; e->v = xrealloc(e->v, sizeof(SbScore *) * (size_t)e->cap); }
    e->v[e->n++] = s;
    return s;
}
/* Score.setScorePoints -> ServerScoreboard.onScoreUpdated */
void sb_score_set(SbScore *s, int value) {
    if (!s) return;
    int old = s->value;
    s->value = value;
    if (old != value || s->force_update) {
        s->force_update = 0;
        if (s->obj->added) { s->client_known = 1; ev_score(s->entry, s->obj, s); }
        mark();
    }
}
void sb_score_add(SbScore *s, int amount) { if (s) sb_score_set(s, (int)((unsigned)s->value + (unsigned)amount)); }

/* Scoreboard.removeObjectiveFromEntity */
void sb_reset_scores(const char *entry, SbObjective *o) {
    if (!entry || !live()) return;
    SbEntry *e = entry_find(entry);
    if (!e) return;
    if (!o) { ev_score(entry, NULL, NULL); entry_drop(e); mark(); return; }   /* broadcastScoreUpdate(name) */
    SbScore *s = entry_score(e, o);
    if (s) {
        for (int k = 0; k < e->n; k++) if (e->v[k] == s) { memmove(e->v + k, e->v + k + 1, sizeof(SbScore *) * (size_t)(e->n - k - 1)); e->n--; break; }
        free(s);
    }
    if (e->n < 1) { ev_score(entry, NULL, NULL); entry_drop(e); mark(); }
    else if (s) { ev_score(entry, o, NULL); mark(); }
}

int sb_entries(const char **out, int max) {
    if (!live()) return 0;
    JKey *k = xmalloc(sizeof(JKey) * (size_t)(S.nent ? S.nent : 1));
    for (int i = 0; i < S.nent; i++) { k[i].hash = S.ents[i]->hash; k[i].seq = S.ents[i]->seq; k[i].idx = i; }
    jsort(k, S.nent, S.jcap_ent);
    int n = 0;
    for (int i = 0; i < S.nent && n < max; i++) out[n++] = S.ents[k[i].idx]->name;
    free(k);
    return n;
}
int sb_entry_scores(const char *entry, SbScore **out, int max) {
    if (!entry || !live()) return 0;
    SbEntry *e = entry_find(entry);
    int n = 0;
    for (int k = 0; e && k < e->n && n < max; k++) out[n++] = e->v[k];
    return n;
}

/* Score.SCORE_COMPARATOR: by value, ties by name reversed (compareToIgnoreCase) */
static int ci_cmp(const char *a, const char *b) {
    for (;; a++, b++) {
        int ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb || !ca) return ca - cb;
    }
}
static int score_cmp(const void *a, const void *b) {
    const SbScore *x = *(SbScore *const *)a, *y = *(SbScore *const *)b;
    if (x->value != y->value) return x->value > y->value ? 1 : -1;
    return ci_cmp(y->entry, x->entry);
}
int sb_sorted_scores(const SbObjective *o, SbScore **out, int max) {
    if (!o || !live()) return 0;
    const char **names = xmalloc(sizeof(char *) * (size_t)(S.nent ? S.nent : 1));
    int ne = sb_entries(names, S.nent);
    SbScore **all = xmalloc(sizeof(SbScore *) * (size_t)(ne ? ne : 1));
    int n = 0;
    for (int i = 0; i < ne; i++) { SbScore *s = entry_score(entry_find(names[i]), o); if (s) all[n++] = s; }
    /* Collections.sort is a stable merge sort: equal keys keep the entitiesScoreObjectives order */
    for (int i = 1; i < n; i++) {
        SbScore *key = all[i];
        int j = i - 1;
        while (j >= 0 && score_cmp(&all[j], &key) > 0) { all[j + 1] = all[j]; j--; }
        all[j + 1] = key;
    }
    int w = n < max ? n : max;
    memcpy(out, all, sizeof(SbScore *) * (size_t)w);
    free(all);
    free(names);
    return w;
}

/* Scoreboard.removeObjective (+ ServerScoreboard.onScoreObjectiveRemoved). The score holders keep their (possibly
 * empty) score maps, so they stay in getObjectiveNames. */
void sb_remove_objective(SbObjective *o) {
    if (!o || !live()) return;
    for (int i = 0; i < SB_SLOTS; i++) if (S.slots[i] == o) sb_set_display_slot(i, NULL);
    for (int i = 0; i < S.nent; i++) {
        SbEntry *e = S.ents[i];
        for (int k = 0; k < e->n; k++)
            if (e->v[k]->obj == o) { free(e->v[k]); memmove(e->v + k, e->v + k + 1, sizeof(SbScore *) * (size_t)(e->n - k - 1)); e->n--; k--; }
    }
    for (int i = 0; i < S.nobj; i++)
        if (S.objs[i] == o) { memmove(S.objs + i, S.objs + i + 1, sizeof(SbObjective *) * (size_t)(S.nobj - i - 1)); S.nobj--; break; }
    S.jsize_obj--;
    free(o->name);
    free(o->display);
    free(o);
    mark();
}

/* ---- teams ---- */
SbTeam *sb_team(const char *name) {
    if (!name || !live()) return NULL;
    for (int i = 0; i < S.nteam; i++) if (!strcmp(S.teams[i]->name, name)) return S.teams[i];
    return NULL;
}
/* Scoreboard.createTeam (+ broadcastTeamCreated) */
SbTeam *sb_create_team(const char *name) {
    if (!name || !live() || jlen(name) > 16 || sb_team(name)) return NULL;
    SbTeam *t = xcalloc(1, sizeof *t);
    t->name = xstrdup(name);
    t->display = xstrdup(name);
    t->prefix = xstrdup("");
    t->suffix = xstrdup("");
    t->friendly_fire = 1;
    t->see_invisibles = 1;
    t->color = SB_RESET;
    t->seq = S.seq_team++;
    if (S.nteam == S.capteam) { S.capteam = S.capteam ? S.capteam * 2 : 8; S.teams = xrealloc(S.teams, sizeof(SbTeam *) * (size_t)S.capteam); }
    S.teams[S.nteam++] = t;
    jgrow(&S.jcap_team, &S.jsize_team);
    ev_team(t, 0, NULL);
    mark();
    return t;
}
static int member_index(const SbTeam *t, const char *entry, int32_t h) {
    for (int i = 0; i < t->member_count; i++) if (t->member_hash[i] == h && !strcmp(t->members[i], entry)) return i;
    return -1;
}
static void member_remove_at(SbTeam *t, int i) {
    free(t->members[i]);
    int tail = t->member_count - i - 1;
    memmove(t->members + i, t->members + i + 1, sizeof(char *) * (size_t)tail);
    memmove(t->member_seq + i, t->member_seq + i + 1, sizeof(unsigned) * (size_t)tail);
    memmove(t->member_hash + i, t->member_hash + i + 1, sizeof(int32_t) * (size_t)tail);
    t->member_count--;
    t->member_jsize--;
    S.members_total--;
}
static void team_free(SbTeam *t) {
    for (int i = 0; i < t->member_count; i++) free(t->members[i]);
    free(t->members); free(t->member_seq); free(t->member_hash);
    free(t->name); free(t->display); free(t->prefix); free(t->suffix);
    free(t);
}
/* Scoreboard.removeTeam (+ broadcastTeamRemove) */
void sb_remove_team(SbTeam *t) {
    if (!t || !live()) return;
    for (int i = 0; i < S.nteam; i++)
        if (S.teams[i] == t) { memmove(S.teams + i, S.teams + i + 1, sizeof(SbTeam *) * (size_t)(S.nteam - i - 1)); S.nteam--; break; }
    S.jsize_team--;
    S.members_total -= t->member_count;
    ev_team(t, 1, NULL);
    team_free(t);
    mark();
}
void sb_team_changed(SbTeam *t) { if (t) { ev_team(t, 2, NULL); mark(); } }
int sb_teams(SbTeam **out, int max) {
    if (!live()) return 0;
    JKey *k = xmalloc(sizeof(JKey) * (size_t)(S.nteam ? S.nteam : 1));
    for (int i = 0; i < S.nteam; i++) { k[i].hash = jhash(S.teams[i]->name); k[i].seq = S.teams[i]->seq; k[i].idx = i; }
    jsort(k, S.nteam, S.jcap_team);
    int n = 0;
    for (int i = 0; i < S.nteam && n < max; i++) out[n++] = S.teams[k[i].idx];
    free(k);
    return n;
}
SbTeam *sb_team_of(const char *entry) {
    if (!entry || !live() || S.members_total <= 0) return NULL;
    int32_t h = jhash(entry);
    for (int i = 0; i < S.nteam; i++) if (member_index(S.teams[i], entry, h) >= 0) return S.teams[i];
    return NULL;
}
/* ServerScoreboard.removePlayerFromTeam */
void sb_leave_team(const char *entry, SbTeam *t) {
    if (!entry || !t || !live()) return;
    int i = member_index(t, entry, jhash(entry));
    if (i < 0) return;
    member_remove_at(t, i);
    ev_team(t, 4, entry);
    mark();
}
int sb_leave_teams(const char *entry) {
    SbTeam *t = sb_team_of(entry);
    if (!t) return 0;
    sb_leave_team(entry, t);
    return 1;
}
/* ServerScoreboard.addPlayerToTeam; -1 for a name longer than 40 (IllegalArgumentException) */
int sb_join_team(const char *entry, const char *team) {
    if (!entry || !team || !live()) return 0;
    if (jlen(entry) > 40) return -1;
    SbTeam *t = sb_team(team);
    if (!t) return 0;
    if (sb_team_of(entry)) sb_leave_teams(entry);
    if (t->member_count == t->member_cap) {
        t->member_cap = t->member_cap ? t->member_cap * 2 : 8;
        t->members = xrealloc(t->members, sizeof(char *) * (size_t)t->member_cap);
        t->member_seq = xrealloc(t->member_seq, sizeof(unsigned) * (size_t)t->member_cap);
        t->member_hash = xrealloc(t->member_hash, sizeof(int32_t) * (size_t)t->member_cap);
    }
    t->members[t->member_count] = xstrdup(entry);
    t->member_seq[t->member_count] = t->next_member_seq++;
    t->member_hash[t->member_count] = jhash(entry);
    t->member_count++;
    jgrow(&t->member_jcap, &t->member_jsize);
    S.members_total++;
    ev_team(t, 3, entry);
    mark();
    return 1;
}
int sb_team_members(const SbTeam *t, const char **out, int max) {
    if (!t) return 0;
    JKey *k = xmalloc(sizeof(JKey) * (size_t)(t->member_count ? t->member_count : 1));
    for (int i = 0; i < t->member_count; i++) { k[i].hash = t->member_hash[i]; k[i].seq = t->member_seq[i]; k[i].idx = i; }
    jsort(k, t->member_count, t->member_jcap);
    int n = 0;
    for (int i = 0; i < t->member_count && n < max; i++) out[n++] = t->members[k[i].idx];
    free(k);
    return n;
}

static void clear_all(void) {
    for (int i = 0; i < S.nobj; i++) { free(S.objs[i]->name); free(S.objs[i]->display); free(S.objs[i]); }
    for (int i = 0; i < S.nent; i++) entry_free(S.ents[i]);
    for (int i = 0; i < S.nteam; i++) team_free(S.teams[i]);
    free(S.objs); free(S.ents); free(S.teams);
    int mirror = S.mirror_used;
    memset(&S, 0, sizeof S);
    S.mirror_used = mirror;
}

/* ================================================================== 4. ScoreboardSaveData */

static void read_nbt(const Nbt *d) {
    const Nbt *l = nbt_get(d, "Objectives");
    for (int i = 0; l && l->type == TAG_LIST && i < l->count; i++) {
        const Nbt *c = l->children[i];
        int cr = sb_criteria_find(nbt_string(c, "CriteriaName", ""));
        if (cr < 0) continue;
        const char *nm = nbt_string(c, "Name", "");
        char *name = jlen(nm) > 16 ? jtrunc(nm, 16) : xstrdup(nm);
        SbObjective *o = sb_add_objective(name, cr);
        free(name);
        if (!o) continue;
        sb_objective_set_display(o, nbt_string(c, "DisplayName", ""));
        sb_objective_set_render(o, !strcmp(nbt_string(c, "RenderType", ""), "hearts") ? SB_HEARTS : SB_INTEGER);
    }
    l = nbt_get(d, "PlayerScores");
    for (int i = 0; l && l->type == TAG_LIST && i < l->count; i++) {
        const Nbt *c = l->children[i];
        SbObjective *o = sb_objective(nbt_string(c, "Objective", ""));
        if (!o) continue;   /* vanilla makes a Score without objective that is never saved again */
        const char *nm = nbt_string(c, "Name", "");
        char *name = jlen(nm) > 40 ? jtrunc(nm, 40) : xstrdup(nm);
        SbScore *s = sb_score(name, o);
        free(name);
        sb_score_set(s, (int)nbt_int(c, "Score", 0));
        if (nbt_get(c, "Locked")) s->locked = nbt_int(c, "Locked", 0) != 0;
    }
    const Nbt *ds = nbt_get(d, "DisplaySlots");
    if (ds && ds->type == TAG_COMPOUND) {
        for (int i = 0; i < SB_SLOTS; i++) {
            char key[16];
            snprintf(key, sizeof key, "slot_%d", i);
            const Nbt *v = nbt_get(ds, key);
            if (!v || v->type != TAG_STRING) continue;
            sb_set_display_slot(i, sb_objective(v->str));
        }
    }
    l = nbt_get(d, "Teams");
    for (int i = 0; l && l->type == TAG_LIST && i < l->count; i++) {
        const Nbt *c = l->children[i];
        const char *nm = nbt_string(c, "Name", "");
        char *name = jlen(nm) > 16 ? jtrunc(nm, 16) : xstrdup(nm);
        SbTeam *t = sb_create_team(name);
        free(name);
        if (!t) continue;   /* createTeam throws for a duplicate name */
        const char *dn = nbt_string(c, "DisplayName", "");
        free(t->display);
        t->display = jlen(dn) > 32 ? jtrunc(dn, 32) : xstrdup(dn);
        const Nbt *tc = nbt_get(c, "TeamColor");
        if (tc && tc->type == TAG_STRING) { int f = sb_formatting_by_name(tc->str); if (f >= 0) t->color = f; }
        free(t->prefix); t->prefix = xstrdup(nbt_string(c, "Prefix", ""));
        free(t->suffix); t->suffix = xstrdup(nbt_string(c, "Suffix", ""));
        const Nbt *v = nbt_get(c, "AllowFriendlyFire");
        if (v && v->type >= TAG_BYTE && v->type <= TAG_DOUBLE) t->friendly_fire = nbt_int(c, "AllowFriendlyFire", 0) != 0;
        v = nbt_get(c, "SeeFriendlyInvisibles");
        if (v && v->type >= TAG_BYTE && v->type <= TAG_DOUBLE) t->see_invisibles = nbt_int(c, "SeeFriendlyInvisibles", 0) != 0;
        int e;
        v = nbt_get(c, "NameTagVisibility");
        if (v && v->type == TAG_STRING && (e = sb_visibility_by_name(v->str)) >= 0) t->nametag = e;
        v = nbt_get(c, "DeathMessageVisibility");
        if (v && v->type == TAG_STRING && (e = sb_visibility_by_name(v->str)) >= 0) t->death_messages = e;
        v = nbt_get(c, "CollisionRule");
        if (v && v->type == TAG_STRING && (e = sb_collision_by_name(v->str)) >= 0) t->collision = e;
        const Nbt *pl = nbt_get(c, "Players");
        for (int k = 0; pl && pl->type == TAG_LIST && k < pl->count; k++)
            if (pl->children[k]->type == TAG_STRING) sb_join_team(pl->children[k]->str ? pl->children[k]->str : "", t->name);
    }
}

static void load(void) {
    if (!S.dir[0]) return;
    char path[1200];
    snprintf(path, sizeof path, "%s/data/scoreboard.dat", S.dir);
    Nbt *root = nbt_load_gzip(path);
    const Nbt *d = root ? nbt_get(root, "data") : NULL;
    if (d) read_nbt(d);
    nbt_free(root);
    S.dirty = 0;   /* the save runnable is registered after ScoreboardSaveData.readFromNBT */
}

static Nbt *write_nbt(void) {
    Nbt *d = nbt_new(TAG_COMPOUND, "data");
    SbObjective **objs = xmalloc(sizeof(SbObjective *) * (size_t)(S.nobj ? S.nobj : 1));
    int no = by_seq_objs(objs, S.nobj);
    Nbt *l = nbt_list("Objectives", TAG_COMPOUND);
    for (int i = 0; i < no; i++) {
        Nbt *c = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_string(c, "Name", objs[i]->name);
        nbt_set_string(c, "CriteriaName", sb_criteria_name(objs[i]->criteria));
        nbt_set_string(c, "DisplayName", objs[i]->display);
        nbt_set_string(c, "RenderType", objs[i]->render == SB_HEARTS ? "hearts" : "integer");
        nbt_add(l, c);
    }
    nbt_add(d, l);
    free(objs);
    const char **names = xmalloc(sizeof(char *) * (size_t)(S.nent ? S.nent : 1));
    int ne = sb_entries(names, S.nent);
    l = nbt_list("PlayerScores", TAG_COMPOUND);
    for (int i = 0; i < ne; i++) {
        SbEntry *e = entry_find(names[i]);
        for (int k = 0; e && k < e->n; k++) {
            Nbt *c = nbt_new(TAG_COMPOUND, NULL);
            nbt_set_string(c, "Name", e->name);
            nbt_set_string(c, "Objective", e->v[k]->obj->name);
            nbt_set_int(c, TAG_INT, "Score", e->v[k]->value);
            nbt_set_int(c, TAG_BYTE, "Locked", e->v[k]->locked);
            nbt_add(l, c);
        }
    }
    nbt_add(d, l);
    free(names);
    SbTeam **teams = xmalloc(sizeof(SbTeam *) * (size_t)(S.nteam ? S.nteam : 1));
    int nt = sb_teams(teams, S.nteam);
    l = nbt_list("Teams", TAG_COMPOUND);
    for (int i = 0; i < nt; i++) {
        SbTeam *t = teams[i];
        Nbt *c = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_string(c, "Name", t->name);
        nbt_set_string(c, "DisplayName", t->display);
        if (t->color >= 0 && t->color < 16) nbt_set_string(c, "TeamColor", TF[t->color].name);
        nbt_set_string(c, "Prefix", t->prefix);
        nbt_set_string(c, "Suffix", t->suffix);
        nbt_set_int(c, TAG_BYTE, "AllowFriendlyFire", t->friendly_fire);
        nbt_set_int(c, TAG_BYTE, "SeeFriendlyInvisibles", t->see_invisibles);
        nbt_set_string(c, "NameTagVisibility", VIS_NAMES[t->nametag]);
        nbt_set_string(c, "DeathMessageVisibility", VIS_NAMES[t->death_messages]);
        nbt_set_string(c, "CollisionRule", COLL_NAMES[t->collision]);
        Nbt *pl = nbt_list("Players", TAG_STRING);
        const char **m = xmalloc(sizeof(char *) * (size_t)(t->member_count ? t->member_count : 1));
        int nm = sb_team_members(t, m, t->member_count);
        for (int k = 0; k < nm; k++) {
            Nbt *s = nbt_new(TAG_STRING, NULL);
            free(s->str);
            s->str = xstrdup(m[k]);
            nbt_add(pl, s);
        }
        free(m);
        nbt_add(c, pl);
        nbt_add(l, c);
    }
    nbt_add(d, l);
    free(teams);
    Nbt *slots = nbt_new(TAG_COMPOUND, "DisplaySlots");
    int any = 0;
    for (int i = 0; i < SB_SLOTS; i++) {
        if (!S.slots[i]) continue;
        char key[16];
        snprintf(key, sizeof key, "slot_%d", i);
        nbt_set_string(slots, key, S.slots[i]->name);
        any = 1;
    }
    if (any) nbt_add(d, slots); else nbt_free(slots);
    return d;
}

/* MapStorage.saveData: {data: ScoreboardSaveData.writeToNBT} gzip-compressed */
static void save_now(void) {
    if (!S.loaded || !S.dirty || !S.dir[0]) return;
    World *w = g_game.world;
    if (w && !strcmp(w->dir, S.dir) && w->read_only) return;
    char dir[1200], path[1200];
    snprintf(dir, sizeof dir, "%s/data", S.dir);
    dir_create(dir);
    snprintf(path, sizeof path, "%s/data/scoreboard.dat", S.dir);
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    nbt_add(root, write_nbt());
    if (!nbt_save_gzip(path, root)) log_warn("scoreboard: could not write %s", path);
    else S.dirty = 0;
    nbt_free(root);
}
void sb_save(void) { if (live()) save_now(); }

static void mirror_clear(void);
void sb_close(void) {
    if (S.loaded) save_now();
    clear_all();
    if (S.mirror_used && !net_active()) mirror_clear();
    S.mirror_used = 0;
}
void sb_clear(void) {
    clear_all();
    S.loaded = 0;
}

/* ================================================================== 5. entities */

/* Entity.getCachedUniqueIdString, or for a player its getName - every player its own, the server's or not */
const char *sb_entity_entry(const Entity *e, char *buf, size_t n) {
    if (e && e->kind == ENT_PLAYER && e->player) { snprintf(buf, n, "%s", entity_player_name(e)); return buf; }
    char u[40];
    uuid_format(e ? e->uuid_most : 0, e ? e->uuid_least : 0, u);
    snprintf(buf, n, "%s", u);
    return buf;
}

/* Entity.getTeam; EntityTameable.getTeam: a tamed animal with a loaded owner is on its owner's team */
SbTeam *sb_entity_team(Entity *e) {
    if (!e || !live() || S.members_total <= 0) return NULL;
    if (e->kind != ENT_PLAYER && e->lv && e->lv->tamed && e->type && (e->type->flags & ETF_TAMEABLE)) {
        Entity *owner = tameable_owner(e);
        if (owner && owner != e) return sb_entity_team(owner);
    }
    char buf[64];
    return sb_team_of(sb_entity_entry(e, buf, sizeof buf));
}
int sb_entity_same_team(Entity *e, Entity *other) {
    if (!e || !other) return 0;
    SbTeam *t = sb_entity_team(e);
    return t && t == sb_entity_team(other);
}
/* EntityPlayer.canAttackPlayer(target), for the attacker */
int sb_can_attack_player(Entity *attacker, Entity *target) {
    /* EntityPlayerMP.canAttackPlayer overrides the team rule with server.properties' pvp: on a server with
     * pvp=false one player can never hurt another, whatever team they are on */
    if (!server_pvp_allowed(target)) return 0;
    SbTeam *t = sb_entity_team(attacker);
    if (!t) return 1;
    if (t != sb_entity_team(target)) return 1;
    return t->friendly_fire;
}

/* the client mirror's view of a team (collision in multiplayer, rendering) */
typedef struct { const void *id; int collision, nametag, see_invisibles; } TeamView;
static const char *client_entry(Entity *e, char *buf, size_t n);
static int client_teams_empty(void);
static TeamView team_view(Entity *e) {
    TeamView v = {NULL, SB_ALWAYS, SB_ALWAYS, 0};
    if (!e) return v;
    if (e->world && !e->world->is_remote && live()) {
        SbTeam *t = sb_entity_team(e);
        if (t) { v.id = t; v.collision = t->collision; v.nametag = t->nametag; v.see_invisibles = t->see_invisibles; }
        return v;
    }
    if (client_teams_empty()) return v;   /* net_team_of finds no member of any team, whoever asks */
    Entity *who = e;
    if (e->kind != ENT_PLAYER && e->lv && e->lv->tamed && e->type && (e->type->flags & ETF_TAMEABLE)) {
        Entity *owner = tameable_owner(e);
        if (owner && owner != e) who = owner;
    }
    char buf[64];
    const NetTeam *t = net_team_of(client_entry(who, buf, sizeof buf));
    if (t) {
        v.id = t;
        int c = sb_collision_by_name(t->collision), nv = sb_visibility_by_name(t->visibility);
        v.collision = c >= 0 ? c : SB_ALWAYS;
        v.nametag = nv >= 0 ? nv : SB_ALWAYS;
        v.see_invisibles = (t->friendly_flags & 2) != 0;
    }
    return v;
}

/* EntitySelectors.getTeamCollisionPredicate(self).apply(other), less canBePushed (the callers test it) */
int sb_collision_ok(Entity *self, Entity *other) {
    if (!self || !other) return 1;
    TeamView a = team_view(self);
    if (a.collision == SB_NEVER) return 0;
    if (other->kind == ENT_PLAYER && other->player && other->player->game_type == 3) return 0;   /* NOT_SPECTATING */
    if (self->world && self->world->is_remote && !(g_game.player && other == &g_game.player->e)) return 0;   /* isUser */
    TeamView b = team_view(other);
    if (b.collision == SB_NEVER) return 0;
    int same = a.id && a.id == b.id;
    if ((a.collision == SB_HIDE_OWN || b.collision == SB_HIDE_OWN) && same) return 0;
    return (a.collision != SB_HIDE_OTHER && b.collision != SB_HIDE_OTHER) || same;
}

const char *sb_display_name(Entity *e, const char *name, char *out, size_t n) {
    SbTeam *t = sb_entity_team(e);
    if (!t) snprintf(out, n, "%s", name);
    else snprintf(out, n, "%s%s%s" SECT "r", t->prefix, name, t->suffix);
    return out;
}

/* EntityPlayerMP.onDeath: ALWAYS (or no team) reaches everyone; HIDE_FOR_OTHER_TEAMS goes to the other members of the
 * team and HIDE_FOR_OWN_TEAM to the players of other teams, neither of which is the dying player itself */
int sb_death_message_shown(Entity *player) {
    SbTeam *t = sb_entity_team(player);
    return !t || t->death_messages == SB_ALWAYS;
}

/* ================================================================== 6. criteria hooks */

static int any_objective_with(int criteria) {
    for (int i = 0; i < S.nobj; i++) if (S.objs[i]->criteria == criteria) return 1;
    return 0;
}

/* EntityPlayerMP.addStat: getObjectivesFromCriteria(stat.getCriteria()) -> increaseScore(amount) */
void sb_on_stat(const char *holder, const char *stat, int amount) {
    if (!stat || !holder || !live() || S.nobj == 0) return;
    int c = sb_criteria_find(stat);
    if (c < 0 || !any_objective_with(c)) return;
    for (int i = 0; i < S.nobj; i++)
        if (S.objs[i]->criteria == c) sb_score_add(sb_score(holder, S.objs[i]), amount);
}
/* EntityPlayerMP.takeStat: the scores become 0 */
void sb_take_stat(const char *holder, const char *stat) {
    if (!stat || !holder || !live() || S.nobj == 0) return;
    int c = sb_criteria_find(stat);
    for (int i = 0; c >= 0 && i < S.nobj; i++)
        if (S.objs[i]->criteria == c) sb_score_set(sb_score(holder, S.objs[i]), 0);
}

static void increment_all(int criteria, const char *entry) {
    for (int i = 0; i < S.nobj; i++) if (S.objs[i]->criteria == criteria) sb_score_add(sb_score(entry, S.objs[i]), 1);
}

/* EntityPlayerMP.awardKillScore(victim) for the killing player: totalKillCount (+ playerKillCount), then
 * awardTeamKillScores: killedByTeam.<killer's colour> for the victim, teamkill.<victim's colour> for the killer */
static void award_kill_score(Entity *killer, Entity *victim) {
    if (killer == victim) return;
    char mbuf[64];
    const char *me = sb_entity_entry(killer, mbuf, sizeof mbuf);
    SbObjective **list = xmalloc(sizeof(SbObjective *) * (size_t)(S.nobj * 3 + 1));
    int n = 0;
    for (int i = 0; i < S.nobj; i++) if (S.objs[i]->criteria == CR_TOTAL_KILLS) list[n++] = S.objs[i];
    if (victim->kind == ENT_PLAYER)
        for (int i = 0; i < S.nobj; i++) if (S.objs[i]->criteria == CR_PLAYER_KILLS) list[n++] = S.objs[i];
    char buf[64];
    const char *vname = sb_entity_entry(victim, buf, sizeof buf);
    SbTeam *kt = sb_team_of(me);
    if (kt && kt->color >= 0 && kt->color < 16) increment_all(CR_KILLED_BY_TEAM + kt->color, vname);
    SbTeam *vt = sb_team_of(vname);
    if (vt && vt->color >= 0 && vt->color < 16)
        for (int i = 0; i < S.nobj; i++) if (S.objs[i]->criteria == CR_TEAMKILL + vt->color) list[n++] = S.objs[i];
    for (int i = 0; i < n; i++) sb_score_add(sb_score(me, list[i]), 1);
    free(list);
}

void sb_on_death(Entity *victim, Entity *attacker) {
    if (!victim || !live() || S.nobj == 0) return;
    if (victim->kind == ENT_PLAYER && victim->player) {
        /* EntityPlayerMP.onDeath: deathCount; then getAttackingEntity().awardKillScore(this, scoreValue, source),
         * whatever the scoreValue - Entity's does nothing to the scoreboard, EntityPlayerMP's counts totalKillCount,
         * playerKillCount and the team kills (and not a player's own kill); addStat(DEATHS) comes through stat_add;
         * takeStat(TIME_SINCE_DEATH) */
        char vbuf[64];
        const char *vname = sb_entity_entry(victim, vbuf, sizeof vbuf);
        increment_all(CR_DEATHS, vname);
        if (attacker && attacker->kind == ENT_PLAYER && attacker->player) award_kill_score(attacker, victim);
        sb_take_stat(vname, "stat.timeSinceDeath");
        return;
    }
    /* EntityLivingBase.onDeath: getAttackingEntity().awardKillScore(this, scoreValue, source) */
    if (attacker && attacker->kind == ENT_PLAYER && attacker->player && victim->lv && victim->lv->score_value >= 0)
        award_kill_score(attacker, victim);
}

/* EntityPlayerMP.onUpdateEntity: each criterion is written (getOrCreateScore + setScorePoints) when its value differs
 * from the last one written by this player object (the lasts start at Integer.MIN_VALUE / Float.MIN_VALUE) */
static void update_criteria(const char *holder, int criteria, int value) {
    for (int i = 0; i < S.nobj; i++) if (S.objs[i]->criteria == criteria) sb_score_set(sb_score(holder, S.objs[i]), value);
}
void sb_player_tick(Player *p) {
    if (!p || !live()) return;
    if (!p->sb_last_set) {
        p->sb_last_set = 1;
        p->sb_last_health = 1.4E-45f;
        p->sb_last_food = p->sb_last_air = p->sb_last_armor = p->sb_last_xp = p->sb_last_level = INT_MIN;
    }
    Entity *e = &p->e;
    char nbuf[64];
    const char *me = sb_entity_entry(e, nbuf, sizeof nbuf);
    float h = e->health + entity_absorption(e);
    if (h != p->sb_last_health) { p->sb_last_health = h; update_criteria(me, CR_HEALTH, (int)ceilf(h)); }
    if (p->food.food_level != p->sb_last_food) { p->sb_last_food = p->food.food_level; update_criteria(me, CR_FOOD, p->sb_last_food); }
    if (e->air != p->sb_last_air) { p->sb_last_air = e->air; update_criteria(me, CR_AIR, p->sb_last_air); }
    int armor = living_total_armor(e);
    if (armor != p->sb_last_armor) { p->sb_last_armor = armor; update_criteria(me, CR_ARMOR, armor); }
    if (p->xp_total != p->sb_last_xp) { p->sb_last_xp = p->xp_total; update_criteria(me, CR_XP, p->sb_last_xp); }
    if (p->xp_level != p->sb_last_level) { p->sb_last_level = p->xp_level; update_criteria(me, CR_LEVEL, p->sb_last_level); }
}

/* ServerWorldEventHandler.onEntityRemoved -> Scoreboard.removeEntity: a dead non-player loses its scores and team */
void sb_entity_removed(Entity *e) {
    if (!e || e->kind == ENT_PLAYER || !e->world || e->world->is_remote) return;
    if (!live() || (S.nent == 0 && S.members_total == 0)) return;
    if (!e->isDead && (!e->lv || e->health > 0.0f)) return;   /* isEntityAlive */
    char buf[64];
    sb_entity_entry(e, buf, sizeof buf);
    sb_reset_scores(buf, NULL);
    sb_leave_teams(buf);
}

/* EntityLivingBase.readEntityFromNBT: "Team" joins the entity's UUID to that team */
void sb_read_entity_team(Entity *e, const Nbt *t) {
    const Nbt *v = t ? nbt_get(t, "Team") : NULL;
    if (!v || v->type != TAG_STRING || !e || !e->world || e->world->is_remote || !live()) return;
    char u[40];
    uuid_format(e->uuid_most, e->uuid_least, u);
    if (sb_join_team(u, v->str ? v->str : "") != 1) log_warn("Unable to add mob to team \"%s\" (that team probably doesn't exist)", v->str ? v->str : "");
}

/* ================================================================== 7. the client mirror */

static void mirror_clear(void) { net_mirror_clear(); }

/* The client scoreboard as ServerScoreboard's packets leave it: the objectives shown in a display slot with the scores
 * the client was sent, every team with its members, the display slots. */
void sb_sync_client(void) {
    if (net_active() || !live()) return;
    if (!S.client_dirty && S.mirror_used) return;
    S.client_dirty = 0;
    S.mirror_used = 1;
    mirror_clear();
    SbObjective **objs = xmalloc(sizeof(SbObjective *) * (size_t)(S.nobj ? S.nobj : 1));
    int n = by_seq_objs(objs, S.nobj);
    for (int i = 0; i < n; i++) {
        SbObjective *o = objs[i];
        if (!o->added) continue;
        NetObjective *m = net_mirror_new_objective();
        snprintf(m->name, sizeof m->name, "%s", o->name);
        snprintf(m->display, sizeof m->display, "%s", o->display);
        m->render_type = o->render == SB_HEARTS;
    }
    free(objs);
    const char **names = xmalloc(sizeof(char *) * (size_t)(S.nent ? S.nent : 1));
    int ne = sb_entries(names, S.nent);
    for (int i = 0; i < ne; i++) {
        SbEntry *e = entry_find(names[i]);
        for (int k = 0; e && k < e->n; k++) {
            SbScore *s = e->v[k];
            if (!s->obj->added || !s->client_known) continue;
            NetScore *m = net_mirror_new_score();
            snprintf(m->entry, sizeof m->entry, "%s", e->name);
            snprintf(m->objective, sizeof m->objective, "%s", s->obj->name);
            m->value = s->value;
        }
    }
    free(names);
    for (int i = 0; i < SB_SLOTS && i < NET_DISPLAY_SLOTS; i++)
        if (S.slots[i]) snprintf(g_net.display_slot[i], sizeof g_net.display_slot[i], "%s", S.slots[i]->name);
    for (int i = 0; i < S.nteam; i++) {
        SbTeam *t = S.teams[i];
        NetTeam *m = net_mirror_new_team();
        snprintf(m->name, sizeof m->name, "%s", t->name);
        snprintf(m->display, sizeof m->display, "%s", t->display);
        snprintf(m->prefix, sizeof m->prefix, "%s", t->prefix);
        snprintf(m->suffix, sizeof m->suffix, "%s", t->suffix);
        m->color = t->color >= 0 && t->color < 16 ? t->color : 21;
        m->friendly_flags = (t->friendly_fire ? 1 : 0) | (t->see_invisibles ? 2 : 0);
        snprintf(m->visibility, sizeof m->visibility, "%s", VIS_NAMES[t->nametag]);
        snprintf(m->collision, sizeof m->collision, "%s", COLL_NAMES[t->collision]);
        const char **mem = xmalloc(sizeof(char *) * (size_t)(t->member_count ? t->member_count : 1));
        int nm = sb_team_members(t, mem, t->member_count);
        for (int k = 0; k < nm; k++) net_mirror_team_add_member(m, mem[k]);
        free(mem);
    }
}

/* the client's name for an entity's score holder: the local player's profile name, other players' names, UUIDs */
static const char *client_entry(Entity *e, char *buf, size_t n) {
    if (g_game.player && e == &g_game.player->e) { snprintf(buf, n, "%s", sb_player_name()); return buf; }
    if (e->kind == ENT_PLAYER) { snprintf(buf, n, "%s", e->custom_name && e->custom_name[0] ? e->custom_name : "Player"); return buf; }
    char u[40];
    uuid_format(e->uuid_most, e->uuid_least, u);
    snprintf(buf, n, "%s", u);
    return buf;
}
/* Scoreboard.getPlayersTeam on the client finds nothing for anyone while no team of the mirror has a member - the
 * case of nearly every world - so the entry name (a UUID formatted per mob, per frame, for the name tag test) need
 * not be made at all. The answer is the same NULL net_team_of gives; SC_TEAMFAST=0 asks it anyway. */
static int client_teams_empty(void) {
    static int on = -1;
    if (on < 0) { const char *s = getenv("SC_TEAMFAST"); on = !(s && !strcmp(s, "0")); }
    if (!on) return 0;
    for (int i = 0; i < g_net.team_cap; i++)
        if (g_net.teams[i].used && g_net.teams[i].member_count > 0) return 0;
    return 1;
}

static const NetTeam *client_team(Entity *e) {
    if (!e || client_teams_empty()) return NULL;
    if (e->kind != ENT_PLAYER && e->lv && e->lv->tamed && e->type && (e->type->flags & ETF_TAMEABLE)) {
        Entity *owner = tameable_owner(e);
        if (owner && owner != e) return client_team(owner);
    }
    char buf[64];
    return net_team_of(client_entry(e, buf, sizeof buf));
}

/* Entity.getDisplayName().getFormattedText() on the client: formatPlayerName(getTeam(), name) */
const char *sb_client_decorate(Entity *e, const char *name, char *out, size_t n) {
    const NetTeam *t = client_team(e);
    if (!t) snprintf(out, n, "%s", name);
    else snprintf(out, n, "%s%s%s", t->prefix, name, t->suffix);
    return out;
}

/* rendering (rnd): the client team's prefix (Render.getTeamColor reads its formatting), "" without a team */
const char *sb_client_team_prefix(Entity *e) {
    const NetTeam *t = client_team(e);
    return t ? t->prefix : "";
}

/* Entity.isInvisibleToPlayer(mc.player) */
int sb_client_invisible_to_player(Entity *e) {
    Player *me = g_game.player;
    if (me && me->game_type == 3) return 0;
    const NetTeam *t = client_team(e);
    if (t && me && client_team(&me->e) == t && (t->friendly_flags & 2)) return 0;
    return e->invisible;
}

/* RenderLivingBase.canRenderName's team switch for an entity other than the local player: -1 when it has no team
 * (the caller applies the usual gui / view entity / riding checks), else the answer */
int sb_client_name_visible(Entity *e, int flag) {
    Player *me = g_game.player;
    if (!e || (me && e == &me->e)) return -1;
    const NetTeam *t = client_team(e);
    if (!t) return -1;
    const NetTeam *mine = me ? client_team(&me->e) : NULL;
    int v = sb_visibility_by_name(t->visibility);
    switch (v < 0 ? SB_ALWAYS : v) {
    case SB_ALWAYS: return flag;
    case SB_NEVER: return 0;
    case SB_HIDE_OTHER: return !mine ? flag : t == mine && ((t->friendly_flags & 2) || flag);
    case SB_HIDE_OWN: return !mine ? flag : t != mine && flag;
    default: return 1;
    }
}

/* RenderPlayer.renderEntityName: "<score> <objective display name>" for the belowName slot (getOrCreateScore on the
 * client: a missing score shows 0) */
int sb_client_below_name(Entity *e, char *out, size_t n) {
    const NetObjective *o = net_display_objective(2);
    if (!o || !e) return 0;
    char buf[64];
    int v = 0;
    if (!net_score_value(client_entry(e, buf, sizeof buf), o->name, &v)) v = 0;
    snprintf(out, n, "%d %s", v, o->display);
    return 1;
}

/* ================================================================== java.util.HashMap order for other callers */
int32_t sb_java_hash(const char *s) { return jhash(s); }
/* ResourceLocation.hashCode: 31 * namespace.hashCode() + path.hashCode() */
int32_t sb_rl_hash(const char *rl) {
    const char *colon = strchr(rl, ':');
    char ns[64];
    if (!colon) return (int32_t)(31u * (uint32_t)jhash("minecraft") + (uint32_t)jhash(rl));
    size_t l = (size_t)(colon - rl) < sizeof ns - 1 ? (size_t)(colon - rl) : sizeof ns - 1;
    memcpy(ns, rl, l);
    ns[l] = 0;
    return (int32_t)(31u * (uint32_t)jhash(ns) + (uint32_t)jhash(colon + 1));
}
/* the iteration order of n distinct keys put into a new HashMap / HashSet in index order: idx[] gets the indices */
void sb_java_order_hashes(const int32_t *hash, int n, int *idx) {
    if (n <= 0) return;
    JKey *k = xmalloc(sizeof(JKey) * (size_t)n);
    int cap = 0, size = 0;
    for (int i = 0; i < n; i++) { k[i].hash = hash[i]; k[i].seq = (unsigned)i; k[i].idx = i; jgrow(&cap, &size); }
    jsort(k, n, cap);
    for (int i = 0; i < n; i++) idx[i] = k[i].idx;
    free(k);
}
void sb_java_order(const char *const *keys, int n, const char **out) {
    if (n <= 0) return;
    int32_t *h = xmalloc(sizeof(int32_t) * (size_t)n);
    int *idx = xmalloc(sizeof(int) * (size_t)n);
    for (int i = 0; i < n; i++) h[i] = jhash(keys[i]);
    sb_java_order_hashes(h, n, idx);
    for (int i = 0; i < n; i++) out[i] = keys[idx[i]];
    free(h);
    free(idx);
}
