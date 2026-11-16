/* mod_lua_mob.c - the fourth part of the sc.* API (mod_lua.c, mod_lua_ext.c, mod_lua_ent.c): what a Forge mob has
 * of its own beyond its numbers and its callbacks.
 *
 *   AI tasks         sc.entities.register{ai = function(mob) ... end}: EntityLiving.initEntityAI, run on the server
 *                    as each mob of the type is made, after the base's own (a Forge override that calls super
 *                    first; sc.ai.clear starts from nothing). sc.ai.add / add_target (EntityAITasks.addTask on
 *                    tasks / targetTasks) take one of vanilla's EntityAIBase classes by name with its constructor's
 *                    arguments, or a task of the mod's own - {should_execute, should_continue, start, update, reset,
 *                    interruptible, mutex} - run by the engine's EntityAITasks exactly as vanilla's are (priorities,
 *                    mutex bits, every third tick, start order). sc.ai.remove / clear / tasks, and what a task does
 *                    with: set_target / target, move_to / stop / no_path, look_at.
 *   models           sc.entities.register{model = {texture_size, parts = {...}, animate, scale, shadow}}: a ModelBase
 *                    built in code - ModelRenderers with their boxes, pivots and children - drawn by a RenderLiving of
 *                    its own, its setRotationAngles a Lua function run once a frame for the mobs being drawn.
 *
 * Everything the engine calls in here holds the bus lock. */
#include "mods.h"
#include "util.h"

#ifdef SC_HAVE_LUA

#include "entity.h"
#include "entity_internal.h"
#include "game.h"
#include "render_mobs.h"
#include "world.h"
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#include "mod_lua_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

World *sv_world(int dim);                  /* server_net.c */
int server_is_running(void);

static const char K_MOBS = 0;        /* "mod:name" -> {ai = fn, animate = fn, mod} */
static const char K_TASKS = 0;       /* handle -> {def = table, self = table, mod, id, dim} */
static const char K_ORIG = 0;        /* sc.entities.register as mod_lua.c made it */

static Entity *g_constructing;       /* the mob whose initEntityAI is running: not in its world yet */
static int g_task_next = 1, g_task_live;

/* interned strings for the tasks' type filters, which the engine's tasks keep as pointers */
static StrMap g_interned;
static const char *intern(const char *s) {
    if (!s) return NULL;
    const char *v = strmap_get(&g_interned, s);
    if (v) return v;
    char *d = xstrdup(s);
    strmap_put(&g_interned, d, d);
    return d;
}

/* the living mob with that id in the running code's world (or the dimension given), or the one being made */
static Entity *arg_mob(lua_State *ls, int idx, int dim_idx) {
    int id = (int)luaL_checknumber(ls, idx);
    if (g_constructing && g_constructing->id == id) return g_constructing;
    World *w = arg_world(ls, dim_idx);
    Entity *e = w ? world_entity_by_id(w, id) : NULL;
    if (!e || !e->lv) luaL_error(ls, "no mob %d", id);
    if (e->world && e->world->is_remote) luaL_error(ls, "a mob's AI is the server's");
    return e;
}

/* ================================================================== AI tasks of the mod's own */

/* calls the task's fn(mob, self); its result's truth, def when it has no such function or returns nil */
static int task_call(Entity *e, AITask *t, const char *fn, int def) {
    int r = def;
    if (!L) return def;
    mods_lock();
    int top = lua_gettop(L);
    reg_get(&K_TASKS);
    lua_rawgeti(L, -1, t->i1);
    if (lua_istable(L, -1)) {
        int entry = lua_gettop(L);
        lua_getfield(L, entry, "def");
        lua_getfield(L, -1, fn);
        if (!lua_isfunction(L, -1) && !strcmp(fn, "should_continue")) {
            /* EntityAIBase.shouldContinueExecuting: shouldExecute unless overridden */
            lua_pop(L, 1);
            lua_getfield(L, -1, "should_execute");
        }
        if (lua_isfunction(L, -1)) {
            char mod[64];
            snprintf(mod, sizeof mod, "%s", tstr(L, entry, "mod", ""));
            push_entity(L, e);
            lua_getfield(L, entry, "self");
            if (modlua_run_as(mod, e->world, 2, 1) && !lua_isnil(L, -1)) r = lua_toboolean(L, -1);
        }
    }
    lua_settop(L, top);
    mods_unlock();
    return r;
}

static int lt_should_execute(Entity *e, AITask *t) { return task_call(e, t, "should_execute", 0); }
static int lt_should_continue(Entity *e, AITask *t) { return task_call(e, t, "should_continue", 0); }
static int lt_interruptible(Entity *e, AITask *t) { return task_call(e, t, "interruptible", 1); }
static void lt_start(Entity *e, AITask *t) { task_call(e, t, "start", 0); }
static void lt_reset(Entity *e, AITask *t) { task_call(e, t, "reset", 0); }
static void lt_update(Entity *e, AITask *t) { task_call(e, t, "update", 0); }

static const AITaskClass AI_LUA = {"LuaTask", 0, lt_should_execute, lt_should_continue, lt_interruptible, lt_start,
                                   lt_reset, lt_update};

/* is handle h still one of a task list's (the mob may have died, or the task been removed) */
static int task_alive(int h, int id, int dim) {
    World *w = server_is_running() ? sv_world(dim) : NULL;
    Entity *e = w ? world_entity_by_id(w, id) : NULL;
    if (!e || !e->lv || e->isDead) return g_constructing && g_constructing->id == id;
    for (int l = 0; l < 2; l++) {
        AITask *list = l ? e->lv->ttasks : e->lv->tasks;
        int n = l ? e->lv->ttask_count : e->lv->task_count;
        for (int i = 0; i < n; i++) if (list[i].cls == &AI_LUA && list[i].i1 == h) return 1;
    }
    return 0;
}

/* the handles of tasks whose mob is gone are let go now and then, as the mobs come and go */
static void tasks_sweep(void) {
    int n = 0;
    reg_get(&K_TASKS);
    lua_pushnil(L);
    while (lua_next(L, -2)) {
        int h = (int)lua_tonumber(L, -2);
        int id = (int)tnum(L, lua_gettop(L), "id", -1), dim = (int)tnum(L, lua_gettop(L), "dim", 0);
        lua_pop(L, 1);
        if (!task_alive(h, id, dim)) { lua_pushvalue(L, -1); lua_pushnil(L); lua_rawset(L, -4); }
        else n++;
    }
    lua_pop(L, 1);
    g_task_live = n;
}

/* ---- vanilla's tasks by name: the class, and its constructor's arguments onto the task's fields */
typedef struct VanillaTask { const char *name; const AITaskClass *cls; int target; } VanillaTask;
static const VanillaTask VANILLA[] = {
    {"swimming", &AI_SWIMMING, 0}, {"wander", &AI_WANDER, 0}, {"wander_avoid_water", &AI_WANDER, 0},
    {"wander_flying", &AI_WANDER_FLYING, 0}, {"look_idle", &AI_LOOK_IDLE, 0}, {"watch_closest", &AI_WATCH_CLOSEST, 0},
    {"panic", &AI_PANIC, 0}, {"mate", &AI_MATE, 0}, {"tempt", &AI_TEMPT, 0}, {"follow_parent", &AI_FOLLOW_PARENT, 0},
    {"eat_grass", &AI_EAT_GRASS, 0}, {"attack_melee", &AI_ATTACK_MELEE, 0}, {"avoid_entity", &AI_AVOID_ENTITY, 0},
    {"leap_at_target", &AI_LEAP_AT_TARGET, 0}, {"move_towards_restriction", &AI_MOVE_TOWARDS_RESTRICTION, 0},
    {"move_towards_target", &AI_MOVE_TOWARDS_TARGET, 0}, {"flee_sun", &AI_FLEE_SUN, 0},
    {"restrict_sun", &AI_RESTRICT_SUN, 0}, {"open_door", &AI_OPEN_DOOR, 0}, {"break_door", &AI_BREAK_DOOR, 0},
    {"restrict_open_door", &AI_RESTRICT_OPEN_DOOR, 0}, {"move_indoors", &AI_MOVE_INDOORS, 0},
    {"move_through_village", &AI_MOVE_THROUGH_VILLAGE, 0}, {"sit", &AI_SIT, 0}, {"follow_owner", &AI_FOLLOW_OWNER, 0},
    {"beg", &AI_BEG, 0}, {"follow", &AI_FOLLOW, 0}, {"play", &AI_PLAY, 0}, {"look_at_villager", &AI_LOOK_AT_VILLAGER, 0},
    {"run_around_like_crazy", &AI_RUN_AROUND_LIKE_CRAZY, 0},
    {"hurt_by_target", &AI_HURT_BY_TARGET, 1}, {"nearest_attackable_target", &AI_NEAREST_ATTACKABLE_TARGET, 1},
    {"target_non_tamed", &AI_TARGET_NON_TAMED, 1}, {"owner_hurt_by_target", &AI_OWNER_HURT_BY_TARGET, 1},
    {"owner_hurt_target", &AI_OWNER_HURT_TARGET, 1}, {"find_nearest_player", &AI_FIND_NEAREST_PLAYER, 1},
    {"find_nearest", &AI_FIND_NEAREST, 1}, {"defend_village", &AI_DEFEND_VILLAGE, 1},
    {NULL, NULL, 0}};

static const VanillaTask *vanilla_task(const char *name) {
    for (int i = 0; VANILLA[i].name; i++) if (!strcmp(VANILLA[i].name, name)) return &VANILLA[i];
    return NULL;
}
static const char *task_name(const AITask *t) {
    if (t->cls == &AI_LUA) return "lua";
    for (int i = 0; VANILLA[i].name; i++) if (VANILLA[i].cls == t->cls) return VANILLA[i].name;
    return t->cls->name ? t->cls->name : "?";
}

/* the constructor's arguments (the table at p) onto t: each vanilla class's names, as its EntityAI* constructor
 * calls them, and the raw fields (speed, speed2, f1, f2, i1, i2, b1, b2, type, type2) for anything else */
static void task_params(lua_State *ls, int p, const char *name, AITask *t) {
    if (!strcmp(name, "wander_avoid_water")) { t->b1 = 1; t->f1 = 0.001f; }
    if (!lua_istable(ls, p)) return;
    t->speed = tnum(ls, p, "speed", t->speed);
    t->speed2 = tnum(ls, p, "speed2", tnum(ls, p, "speed_near", t->speed2));
    t->f1 = (float)tnum(ls, p, "f1", tnum(ls, p, "distance", tnum(ls, p, "motion_y", tnum(ls, p, "probability", t->f1))));
    t->f2 = (float)tnum(ls, p, "f2", tnum(ls, p, "max_distance", t->f2));
    t->i1 = (int)tnum(ls, p, "i1", t->i1);
    t->i2 = (int)tnum(ls, p, "i2", t->i2);
    t->b1 = tbool(ls, p, "b1", t->b1);
    t->b2 = tbool(ls, p, "b2", t->b2);
    if (!strcmp(name, "watch_closest")) t->f2 = (float)tnum(ls, p, "chance", t->f2);
    if (!strcmp(name, "wander") || !strcmp(name, "nearest_attackable_target") || !strcmp(name, "target_non_tamed"))
        t->i1 = (int)tnum(ls, p, "chance", t->i1);
    if (!strcmp(name, "attack_melee")) t->b1 = tbool(ls, p, "long_memory", t->b1);
    if (!strcmp(name, "nearest_attackable_target") || !strcmp(name, "target_non_tamed")) {
        t->b1 = tbool(ls, p, "check_sight", 1);
        t->b2 = tbool(ls, p, "nearby_only", t->b2);
    }
    if (!strcmp(name, "hurt_by_target")) t->i1 = tbool(ls, p, "call_for_help", t->i1);
    if (!strcmp(name, "tempt")) t->b1 = tbool(ls, p, "scared_by_movement", t->b1);
    if (!strcmp(name, "open_door")) t->b1 = tbool(ls, p, "close_door", t->b1);
    if (!strcmp(name, "move_through_village")) t->b1 = tbool(ls, p, "nocturnal", t->b1);
    if (!strcmp(name, "follow_owner")) { t->f1 = (float)tnum(ls, p, "min_distance", t->f1); t->f2 = (float)tnum(ls, p, "max_distance", t->f2); }
    lua_getfield(ls, p, "type");
    if (lua_isstring(ls, -1)) t->type_name = intern(lua_tostring(ls, -1));
    lua_pop(ls, 1);
    lua_getfield(ls, p, "type2");
    if (lua_isnil(ls, -1)) { lua_pop(ls, 1); lua_getfield(ls, p, "excluded"); }
    if (lua_isstring(ls, -1)) t->type_name2 = intern(lua_tostring(ls, -1));
    lua_pop(ls, 1);
    /* EntityAITempt's temptItems */
    lua_getfield(ls, p, "items");
    for (int i = 1; lua_istable(ls, -1) && i <= (int)lua_objlen(ls, -1) && t->item_count < 16; i++) {
        lua_rawgeti(ls, -1, i);
        const Item *it = lua_isstring(ls, -1) ? item_by_name(lua_tostring(ls, -1)) : NULL;
        if (it) t->items[t->item_count++] = it->id;
        lua_pop(ls, 1);
    }
    lua_pop(ls, 1);
}

/* sc.ai.add(id, priority, task [, params]) / sc.ai.add_target(...): EntityAITasks.addTask on tasks / targetTasks. task is
 * a vanilla class's name, or a table of the mod's own task. Returns the task: its name, or the handle of the mod's. */
static int ai_add_common(lua_State *ls, int target) {
    Entity *e = arg_mob(ls, 1, 5);
    int priority = (int)luaL_checknumber(ls, 2);
    AITask *t;
    if (lua_istable(ls, 3)) {
        int h = g_task_next++;
        t = target ? ai_add_target(e, priority, &AI_LUA) : ai_add(e, priority, &AI_LUA);
        t->i1 = h;
        t->mutex = (int)tnum(ls, 3, "mutex", 0);       /* EntityAIBase.setMutexBits */
        reg_get(&K_TASKS);
        lua_createtable(ls, 0, 5);
        lua_pushvalue(ls, 3); lua_setfield(ls, -2, "def");
        lua_getfield(ls, 3, "self");
        if (!lua_istable(ls, -1)) { lua_pop(ls, 1); lua_newtable(ls); }
        lua_setfield(ls, -2, "self");
        lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
        lua_pushinteger(ls, e->id); lua_setfield(ls, -2, "id");
        lua_pushinteger(ls, e->world ? e->world->dimension : 0); lua_setfield(ls, -2, "dim");
        lua_rawseti(ls, -2, h);
        lua_pop(ls, 1);
        if (++g_task_live > 256 && (g_task_next & 255) == 0) tasks_sweep();
        lua_pushinteger(ls, h);
        return 1;
    }
    const char *name = luaL_checkstring(ls, 3);
    const VanillaTask *v = vanilla_task(name);
    if (!v) return luaL_error(ls, "no AI task \"%s\"", name);
    t = target ? ai_add_target(e, priority, v->cls) : ai_add(e, priority, v->cls);
    task_params(ls, 4, name, t);
    lua_pushstring(ls, name);
    return 1;
}
static int l_ai_add(lua_State *ls) { return ai_add_common(ls, 0); }
static int l_ai_add_target(lua_State *ls) { return ai_add_common(ls, 1); }

/* sc.ai.remove(id, task [, "target"]): EntityAITasks.removeTask (a vanilla class's name: the first of it; a handle) */
static int l_ai_remove(lua_State *ls) {
    Entity *e = arg_mob(ls, 1, 4);
    int target = lua_isstring(ls, 3) && !strcmp(lua_tostring(ls, 3), "target");
    if (lua_isnumber(ls, 2)) {
        int h = (int)lua_tonumber(ls, 2);
        for (int l = 0; l < 2; l++) {
            AITask *list = l ? e->lv->ttasks : e->lv->tasks;
            int *n = l ? &e->lv->ttask_count : &e->lv->task_count;
            for (int i = 0; i < *n; i++) {
                if (list[i].cls != &AI_LUA || list[i].i1 != h) continue;
                if (list[i].using_) { list[i].using_ = 0; lt_reset(e, &list[i]); }
                memmove(&list[i], &list[i + 1], sizeof(AITask) * (size_t)(*n - i - 1));
                (*n)--;
                lua_pushboolean(ls, 1);
                return 1;
            }
        }
        lua_pushboolean(ls, 0);
        return 1;
    }
    const VanillaTask *v = vanilla_task(luaL_checkstring(ls, 2));
    if (!v) return luaL_error(ls, "no AI task \"%s\"", lua_tostring(ls, 2));
    int had = ai_find(e, v->cls, target) != NULL;
    ai_remove(e, v->cls, target);
    lua_pushboolean(ls, had);
    return 1;
}

/* sc.ai.clear(id [, "target" | "all"]): every task of the list goes (each executing one reset first) */
static int l_ai_clear(lua_State *ls) {
    Entity *e = arg_mob(ls, 1, 3);
    const char *which = lua_isstring(ls, 2) ? lua_tostring(ls, 2) : "tasks";
    if (strcmp(which, "target")) ai_clear_tasks(e, 0);
    if (!strcmp(which, "target") || !strcmp(which, "all")) ai_clear_tasks(e, 1);
    return 0;
}

/* sc.ai.tasks(id) -> {{name, priority, mutex, running, target, handle}...}: EntityAITasks.taskEntries, both lists */
static int l_ai_tasks(lua_State *ls) {
    Entity *e = arg_mob(ls, 1, 2);
    int k = 0;
    lua_newtable(ls);
    for (int l = 0; l < 2; l++) {
        AITask *list = l ? e->lv->ttasks : e->lv->tasks;
        int n = l ? e->lv->ttask_count : e->lv->task_count;
        for (int i = 0; i < n; i++) {
            lua_createtable(ls, 0, 6);
            lua_pushstring(ls, task_name(&list[i])); lua_setfield(ls, -2, "name");
            lua_pushinteger(ls, list[i].priority); lua_setfield(ls, -2, "priority");
            lua_pushinteger(ls, list[i].mutex); lua_setfield(ls, -2, "mutex");
            lua_pushboolean(ls, list[i].using_ != 0); lua_setfield(ls, -2, "running");
            lua_pushboolean(ls, l); lua_setfield(ls, -2, "target");
            if (list[i].cls == &AI_LUA) { lua_pushinteger(ls, list[i].i1); lua_setfield(ls, -2, "handle"); }
            lua_rawseti(ls, -2, ++k);
        }
    }
    return 1;
}

/* sc.ai.set_target(id, target_id | nil) / sc.ai.target(id): EntityLiving.setAttackTarget / getAttackTarget */
static int l_ai_set_target(lua_State *ls) {
    Entity *e = arg_mob(ls, 1, 3);
    Entity *t = lua_isnumber(ls, 2) && e->world ? world_entity_by_id(e->world, (int)lua_tonumber(ls, 2)) : NULL;
    living_set_attack_target(e, t);
    return 0;
}
static int l_ai_target(lua_State *ls) { push_entity(ls, living_attack_target(arg_mob(ls, 1, 2))); return 1; }

/* sc.ai.move_to(id, x, y, z [, speed]) -> a path was found (PathNavigate.tryMoveToXYZ); stop (clearPath); no_path */
static int l_ai_move_to(lua_State *ls) {
    Entity *e = arg_mob(ls, 1, 6);
    lua_pushboolean(ls, nav_try_move_to_xyz(e, luaL_checknumber(ls, 2), luaL_checknumber(ls, 3), luaL_checknumber(ls, 4),
                                            luaL_optnumber(ls, 5, 1.0)));
    return 1;
}
static int l_ai_stop(lua_State *ls) { nav_clear(arg_mob(ls, 1, 2)); return 0; }
static int l_ai_no_path(lua_State *ls) { lua_pushboolean(ls, nav_no_path(arg_mob(ls, 1, 2))); return 1; }

/* sc.ai.look_at(id, x, y, z [, yaw_speed, pitch_speed]): EntityLookHelper.setLookPosition */
static int l_ai_look_at(lua_State *ls) {
    Entity *e = arg_mob(ls, 1, 7);
    LookHelper *lh = &e->lv->look;
    lh->x = luaL_checknumber(ls, 2); lh->y = luaL_checknumber(ls, 3); lh->z = luaL_checknumber(ls, 4);
    lh->dyaw = (float)luaL_optnumber(ls, 5, 10.0);
    lh->dpitch = (float)luaL_optnumber(ls, 6, 40.0);
    lh->looking = 1;
    return 0;
}

/* mods.c, as a mob of a Lua type is made (entity_create's tail): its initEntityAI, on the server */
static void lua_mob_created(const ModEntityDef *d, Entity *e) {
    char key[160];
    if (!L || !e->lv || !e->world || e->world->is_remote) return;
    mods_lock();
    snprintf(key, sizeof key, "%s:%s", d->mod, d->name);
    reg_get(&K_MOBS);
    lua_getfield(L, -1, key);
    lua_remove(L, -2);
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "ai");
        if (lua_isfunction(L, -1)) {
            Entity *saved = g_constructing;
            g_constructing = e;
            push_entity(L, e);
            modlua_run_as(d->mod, e->world, 1, 0);
            g_constructing = saved;
        } else lua_pop(L, 1);
    }
    lua_pop(L, 1);
    mods_unlock();
}

/* ================================================================== models built in code */

#define LM_MAX_PARTS 64
typedef struct LuaBox { float x, y, z, delta; int dx, dy, dz, u, v, has_uv, mirror; } LuaBox;
typedef struct LuaPart {
    char name[32];
    int parent;                   /* -1: a top-level part */
    float rest[9];                /* rotationPoint, rotateAngle, offset as defined */
    int u, v, mirror, hidden;
    int box_first, box_count;
} LuaPart;
typedef struct LuaModelDef {
    char type[160];
    char texture[192];
    int tex_w, tex_h;
    float shadow, scale;
    int nparts;
    LuaPart parts[LM_MAX_PARTS];
    LuaBox *boxes;
    int nboxes;
    int animated;                 /* it has an animate function */
    const EntityType *etype;      /* resolved once the types exist */
} LuaModelDef;

static LuaModelDef **g_models;
static int g_model_count;

typedef struct LuaModel { Model base; const LuaModelDef *def; MPart *parts[LM_MAX_PARTS]; } LuaModel;

/* the pose a frame worked out for a mob: per part rotationPoint, rotateAngle, offset, and showModel */
typedef struct Pose { int id, used, frame; const LuaModelDef *def; float v[LM_MAX_PARTS][9]; uint8_t show[LM_MAX_PARTS]; } Pose;
static Pose *g_poses;
static int g_pose_cap, g_pose_count, g_frame;
static World *g_pose_world;

static Pose *pose_find(int id, int create) {
    if (!g_pose_cap) {
        if (!create) return NULL;
        g_pose_cap = 256;
        g_poses = xcalloc((size_t)g_pose_cap, sizeof *g_poses);
    }
    if (create && (g_pose_count + 1) * 2 > g_pose_cap) {
        /* grown, dropping the poses of mobs no frame has drawn lately */
        Pose *old = g_poses;
        int oc = g_pose_cap;
        g_pose_cap *= 2;
        g_poses = xcalloc((size_t)g_pose_cap, sizeof *g_poses);
        g_pose_count = 0;
        for (int i = 0; i < oc; i++) {
            if (!old[i].used || g_frame - old[i].frame > 200) continue;
            Pose *n = pose_find(old[i].id, 1);
            *n = old[i];
        }
        free(old);
    }
    unsigned h = ((unsigned)id * 2654435761u) & (unsigned)(g_pose_cap - 1);
    for (;;) {
        Pose *p = &g_poses[h];
        if (!p->used) {
            if (!create) return NULL;
            memset(p, 0, sizeof *p);
            p->used = 1;
            p->id = id;
            g_pose_count++;
            return p;
        }
        if (p->id == id) return p;
        h = (h + 1) & (unsigned)(g_pose_cap - 1);
    }
}

static const LuaModelDef *model_def_of(const char *type) {
    for (int i = 0; i < g_model_count; i++) if (!strcmp(g_models[i]->type, type)) return g_models[i];
    return NULL;
}

/* ModelBase.render: the top-level parts, each drawing its children */
static void lm_render(Model *m, Entity *e, float f, float f2, float f3, float f4, float f5, float scale) {
    LuaModel *lm = (LuaModel *)m;
    (void)e; (void)f; (void)f2; (void)f3; (void)f4; (void)f5;
    for (int i = 0; i < lm->def->nparts; i++) if (lm->def->parts[i].parent < 0) mp_render(lm->parts[i], scale);
}

/* setRotationAngles: the pose the frame's animate worked out for this mob, else the parts as defined */
static void lm_set_angles(Model *m, float f, float f2, float f3, float f4, float f5, float scale, Entity *e) {
    LuaModel *lm = (LuaModel *)m;
    const LuaModelDef *d = lm->def;
    const Pose *p = e && d->animated ? pose_find(e->id, 0) : NULL;
    (void)f; (void)f2; (void)f3; (void)f4; (void)f5; (void)scale;
    if (p && p->def != d) p = NULL;
    for (int i = 0; i < d->nparts; i++) {
        MPart *mp = lm->parts[i];
        const float *v = p ? p->v[i] : d->parts[i].rest;
        mp->rpx = v[0]; mp->rpy = v[1]; mp->rpz = v[2];
        mp->rx = v[3]; mp->ry = v[4]; mp->rz = v[5];
        mp->ox = v[6]; mp->oy = v[7]; mp->oz = v[8];
        mp->show = p ? p->show[i] : !d->parts[i].hidden;
    }
}

/* preRenderCallback: the model's scale */
static void lm_pre_render(LivingRenderer *r, Entity *e, float partial) {
    const LuaModelDef *d = r->data;
    (void)e; (void)partial;
    if (d->scale != 1.0f) glScalef(d->scale, d->scale, d->scale);
}

static Model *build_model(const LuaModelDef *d) {
    LuaModel *lm = xcalloc(1, sizeof *lm);
    model_init(&lm->base, "LuaModel", d->tex_w, d->tex_h);
    lm->def = d;
    for (int i = 0; i < d->nparts; i++) {
        const LuaPart *pd = &d->parts[i];
        MPart *p = mp_new(&lm->base, pd->u, pd->v);    /* new ModelRenderer(this, u, v): in boxList */
        p->mirror = (unsigned char)pd->mirror;
        for (int k = 0; k < pd->box_count; k++) {
            const LuaBox *b = &d->boxes[pd->box_first + k];
            if (b->has_uv) mp_tex_offset(p, b->u, b->v);
            mp_add_box_m(p, b->x, b->y, b->z, b->dx, b->dy, b->dz, b->delta, b->mirror >= 0 ? b->mirror : pd->mirror);
        }
        mp_set_rp(p, pd->rest[0], pd->rest[1], pd->rest[2]);
        p->rx = pd->rest[3]; p->ry = pd->rest[4]; p->rz = pd->rest[5];
        p->ox = pd->rest[6]; p->oy = pd->rest[7]; p->oz = pd->rest[8];
        lm->parts[i] = p;
    }
    for (int i = 0; i < d->nparts; i++) if (d->parts[i].parent >= 0) mp_add_child(lm->parts[d->parts[i].parent], lm->parts[i]);
    lm->base.render = lm_render;
    lm->base.set_angles = lm_set_angles;
    return &lm->base;
}

/* render_mobs.c, as it registers the mod mobs' renderers: a Lua mob with a model of its own gets a RenderLiving of it
 * (the borrowed renderer otherwise). 1 when it was this one's. */
static int lua_mob_renderer(const ModEntityDef *d) {
    char type[160];
    snprintf(type, sizeof type, "%s:%s", d->mod, d->name);
    const LuaModelDef *md = model_def_of(type);
    if (!md) return 0;
    LivingRenderer *r = rl_new(build_model(md), md->shadow, md->texture);
    r->pre_render = lm_pre_render;
    r->data = (void *)md;
    EntityRenderDef def;
    memset(&def, 0, sizeof def);
    def.type = xstrdup(type);
    def.living = r;
    render_register(&def);
    return 1;
}

/* the texture path a model's skin is drawn from: the mod layer's path form, textures/<mod>/entity/<x>.png */
static void model_texture(char *out, size_t cap, const char *mod, const char *tex) {
    const char *colon = strchr(tex, ':');
    if (colon) {
        const char *path = colon + 1, *slash = strchr(path, '/');
        if (slash) snprintf(out, cap, "%.*s/%.*s/%s", (int)(slash - path), path, (int)(colon - tex), tex, slash + 1);
        else snprintf(out, cap, "%s", path);
    } else snprintf(out, cap, "textures/%s/entity/%s.png", mod, tex);
}

static float tnum3(lua_State *ls, int t, const char *k, int i, float def) {
    float v = def;
    lua_getfield(ls, t, k);
    if (lua_istable(ls, -1)) { lua_rawgeti(ls, -1, i + 1); if (lua_isnumber(ls, -1)) v = (float)lua_tonumber(ls, -1); lua_pop(ls, 1); }
    lua_pop(ls, 1);
    return v;
}

/* sc.entities.register's model table into a definition; an error message or NULL */
static const char *model_def(lua_State *ls, int m, const char *mod, const char *name, const char *texture, LuaModelDef **out) {
    static char err[200];
    LuaModelDef *d = xcalloc(1, sizeof *d);
    snprintf(d->type, sizeof d->type, "%s:%s", mod, name);
    d->tex_w = (int)tnum3(ls, m, "texture_size", 0, 64);
    d->tex_h = (int)tnum3(ls, m, "texture_size", 1, 32);
    d->shadow = (float)tnum(ls, m, "shadow", 0.5);
    d->scale = (float)tnum(ls, m, "scale", 1.0);
    model_texture(d->texture, sizeof d->texture, mod, tstr(ls, m, "texture", texture[0] ? texture : name));
    lua_getfield(ls, m, "animate");
    d->animated = lua_isfunction(ls, -1);
    lua_pop(ls, 1);
    lua_getfield(ls, m, "parts");
    if (!lua_istable(ls, -1)) { free(d); lua_pop(ls, 1); return "a model has parts = {{name, pivot, boxes}, ...}"; }
    int parts = lua_gettop(ls), cap = 16;
    d->boxes = xmalloc(sizeof *d->boxes * (size_t)cap);
    for (int i = 1; i <= (int)lua_objlen(ls, parts); i++) {
        if (d->nparts == LM_MAX_PARTS) { snprintf(err, sizeof err, "a model has at most %d parts", LM_MAX_PARTS); goto bad; }
        lua_rawgeti(ls, parts, i);
        int p = lua_gettop(ls);
        LuaPart *pd = &d->parts[d->nparts];
        snprintf(pd->name, sizeof pd->name, "%s", tstr(ls, p, "name", ""));
        if (!pd->name[0]) { snprintf(err, sizeof err, "model part %d has no name", i); goto bad; }
        pd->parent = -1;
        const char *parent = tstr(ls, p, "parent", "");
        for (int k = 0; parent[0] && k < d->nparts; k++) if (!strcmp(d->parts[k].name, parent)) pd->parent = k;
        if (parent[0] && pd->parent < 0) { snprintf(err, sizeof err, "model part %s: its parent %s is not a part before it", pd->name, parent); goto bad; }
        for (int k = 0; k < 3; k++) {
            pd->rest[k] = tnum3(ls, p, "pivot", k, 0.0f);
            pd->rest[3 + k] = tnum3(ls, p, "rotation", k, 0.0f);
            pd->rest[6 + k] = tnum3(ls, p, "offset", k, 0.0f);
        }
        pd->u = (int)tnum3(ls, p, "uv", 0, 0);
        pd->v = (int)tnum3(ls, p, "uv", 1, 0);
        pd->mirror = tbool(ls, p, "mirror", 0);
        pd->hidden = tbool(ls, p, "hidden", 0);
        pd->box_first = d->nboxes;
        lua_getfield(ls, p, "boxes");
        for (int k = 1; lua_istable(ls, -1) && k <= (int)lua_objlen(ls, -1); k++) {
            lua_rawgeti(ls, -1, k);
            int b = lua_gettop(ls);
            if (!lua_istable(ls, b) || lua_objlen(ls, b) < 6) { snprintf(err, sizeof err, "model part %s: a box is {x, y, z, width, height, depth [, delta]}", pd->name); goto bad; }
            if (d->nboxes == cap) { cap *= 2; d->boxes = xrealloc(d->boxes, sizeof *d->boxes * (size_t)cap); }
            LuaBox *bx = &d->boxes[d->nboxes++];
            float v[7] = {0};
            for (int j = 0; j < 7; j++) { lua_rawgeti(ls, b, j + 1); v[j] = (float)lua_tonumber(ls, -1); lua_pop(ls, 1); }
            bx->x = v[0]; bx->y = v[1]; bx->z = v[2];
            bx->dx = (int)v[3]; bx->dy = (int)v[4]; bx->dz = (int)v[5];
            bx->delta = v[6];
            lua_getfield(ls, b, "uv");
            bx->has_uv = lua_istable(ls, -1);
            lua_pop(ls, 1);
            bx->u = (int)tnum3(ls, b, "uv", 0, 0);
            bx->v = (int)tnum3(ls, b, "uv", 1, 0);
            lua_getfield(ls, b, "mirror");
            bx->mirror = lua_isnil(ls, -1) ? -1 : lua_toboolean(ls, -1);
            lua_pop(ls, 2);
            pd->box_count++;
        }
        lua_pop(ls, 2);
        d->nparts++;
    }
    lua_pop(ls, 1);
    *out = d;
    return NULL;
bad:
    lua_settop(ls, parts - 1);
    free(d->boxes);
    free(d);
    return err;
}

/* the frame's poses (mod_lua_ext.c's drawing works the same way): once a frame, before anything is drawn, and only if
 * the locks are free - a frame that comes while the server ticks draws the last poses again */
static void mob_frame(void *ctx, int passes, float partial, int width, int height) {
    World *w = g_game.world;
    (void)ctx; (void)passes; (void)width; (void)height;
    if (!L || !w || !g_game.player || !g_model_count) return;
    if (w != g_pose_world) { g_pose_count = 0; if (g_poses) memset(g_poses, 0, sizeof *g_poses * (size_t)g_pose_cap); g_pose_world = w; }
    if (!mods_lock_try()) return;
    g_frame++;
    Entity *local[256];
    int n = 0;
    Entity *pe = &g_game.player->e;
    Entity **all = living_query_all(w, NULL, aabb(pe->posX - 128, pe->posY - 128, pe->posZ - 128, pe->posX + 128,
                                               pe->posY + 128, pe->posZ + 128), NULL, NULL, local, 256, &n);
    for (int i = 0; i < n; i++) {
        Entity *e = all[i];
        if (!e->type || !e->lv || e->kind == ENT_PLAYER) continue;
        const LuaModelDef *d = NULL;
        for (int k = 0; k < g_model_count && !d; k++) if (g_models[k]->etype == e->type && g_models[k]->animated) d = g_models[k];
        if (!d) continue;
        /* RenderLivingBase.doRender's arguments to setRotationAngles, as it works them out for this frame */
        float yaw_body = rm_interp_rot(e->prevRenderYawOffset, e->renderYawOffset, partial);
        float yaw_head = rm_interp_rot(e->prevRotationYawHead, e->rotationYawHead, partial);
        float pitch = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * partial;
        float amount = e->prevLimbSwingAmount + (e->limbSwingAmount - e->prevLimbSwingAmount) * partial;
        float swing = e->limbSwing - e->limbSwingAmount * (1.0f - partial);
        if (ent_is_child(e)) swing *= 3.0f;
        if (amount > 1.0f) amount = 1.0f;
        Pose *p = pose_find(e->id, 1);
        p->def = d;
        p->frame = g_frame;
        int base = lua_gettop(L);
        static const char *const F[9] = {"x", "y", "z", "rx", "ry", "rz", "ox", "oy", "oz"};
        /* the pose table: each part's rest values, for the function to change */
        lua_createtable(L, 0, d->nparts);
        for (int k = 0; k < d->nparts; k++) {
            lua_createtable(L, 0, 10);
            for (int j = 0; j < 9; j++) { lua_pushnumber(L, d->parts[k].rest[j]); lua_setfield(L, -2, F[j]); }
            lua_pushboolean(L, !d->parts[k].hidden); lua_setfield(L, -2, "visible");
            lua_setfield(L, -2, d->parts[k].name);
        }
        int pose = lua_gettop(L);
        reg_get(&K_MOBS);
        lua_getfield(L, -1, d->type);
        lua_remove(L, -2);
        char mod[64] = "";
        if (lua_istable(L, -1)) {
            snprintf(mod, sizeof mod, "%s", tstr(L, lua_gettop(L), "mod", ""));
            lua_getfield(L, -1, "animate");
            lua_remove(L, -2);
        }
        if (lua_isfunction(L, -1)) {
            lua_pushvalue(L, pose);
            push_entity(L, e);
            lua_createtable(L, 0, 9);
            lua_pushnumber(L, swing); lua_setfield(L, -2, "limb_swing");
            lua_pushnumber(L, amount); lua_setfield(L, -2, "limb_amount");
            lua_pushnumber(L, (float)e->ticksExisted + partial); lua_setfield(L, -2, "age");
            lua_pushnumber(L, yaw_head - yaw_body); lua_setfield(L, -2, "head_yaw");
            lua_pushnumber(L, pitch); lua_setfield(L, -2, "head_pitch");
            lua_pushnumber(L, partial); lua_setfield(L, -2, "partial");
            lua_pushnumber(L, rl_swing_progress(e, partial)); lua_setfield(L, -2, "swing_progress");
            lua_pushboolean(L, ent_is_child(e)); lua_setfield(L, -2, "child");
            lua_pushinteger(L, e->hurtTime); lua_setfield(L, -2, "hurt_time");
            modlua_run_as(mod, w, 3, 0);
        }
        /* what the function left in the pose table, read back - raw and without raising ([luaevents]: the pose is
         * the mod's table, and pose.claw.rx = "x" ended the process from here, outside any protected call) */
        for (int k = 0; k < d->nparts; k++) {
            lua_pushstring(L, d->parts[k].name);
            lua_rawget(L, pose);
            for (int j = 0; j < 9; j++) p->v[k][j] = (float)modlua_rnum(L, -1, F[j], d->parts[k].rest[j]);
            p->show[k] = (uint8_t)modlua_rbool(L, -1, "visible", !d->parts[k].hidden);
            lua_pop(L, 1);
        }
        lua_settop(L, base);
    }
    if (all != local) free(all);
    mods_unlock();
}

/* sc.entities.register: a model table and an ai function are this file's; the rest is mod_lua.c's as it was */
static int l_entity_register(lua_State *ls) {
    luaL_checktype(ls, 1, LUA_TTABLE);
    const char *name = tstr(ls, 1, "name", "");
    LuaModelDef *md = NULL;
    lua_getfield(ls, 1, "model");
    int model_table = lua_istable(ls, -1);
    lua_pop(ls, 1);
    if (model_table) {
        const char *err = model_def(ls, (lua_getfield(ls, 1, "model"), lua_gettop(ls)), cur_mod(ls), name, tstr(ls, 1, "texture", ""), &md);
        lua_pop(ls, 1);
        if (err) return luaL_error(ls, "%s", err);
    }
    /* the definition without the model table, for mod_lua.c, which knows a model by a vanilla type's name */
    lua_newtable(ls);
    lua_pushnil(ls);
    while (lua_next(ls, 1)) {
        if (lua_type(ls, -2) == LUA_TSTRING && model_table && !strcmp(lua_tostring(ls, -2), "model")) { lua_pop(ls, 1); continue; }
        lua_pushvalue(ls, -2);
        lua_insert(ls, -2);
        lua_rawset(ls, -4);
    }
    int copy = lua_gettop(ls);
    reg_get(&K_ORIG);
    lua_getfield(ls, -1, "entity_register");
    lua_remove(ls, -2);
    lua_pushvalue(ls, copy);
    lua_call(ls, 1, 1);
    const char *full = lua_tostring(ls, -1);
    if (md) {
        g_models = xrealloc(g_models, sizeof *g_models * (size_t)(g_model_count + 1));
        g_models[g_model_count++] = md;
    }
    lua_getfield(ls, 1, "ai");
    int has_ai = lua_isfunction(ls, -1);
    lua_pop(ls, 1);
    if (has_ai || (md && md->animated)) {
        reg_get(&K_MOBS);
        lua_createtable(ls, 0, 3);
        lua_getfield(ls, 1, "ai"); lua_setfield(ls, -2, "ai");
        if (md) { lua_getfield(ls, 1, "model"); lua_getfield(ls, -1, "animate"); lua_remove(ls, -2); lua_setfield(ls, -2, "animate"); }
        lua_pushstring(ls, cur_mod(ls)); lua_setfield(ls, -2, "mod");
        lua_setfield(ls, -2, full);
        lua_pop(ls, 1);
    }
    return 1;
}

void modlua_mob_open(void) {
    static const luaL_Reg AI_F[] = {
        {"add", l_ai_add}, {"add_target", l_ai_add_target}, {"remove", l_ai_remove}, {"clear", l_ai_clear},
        {"tasks", l_ai_tasks}, {"set_target", l_ai_set_target}, {"target", l_ai_target}, {"move_to", l_ai_move_to},
        {"stop", l_ai_stop}, {"no_path", l_ai_no_path}, {"look_at", l_ai_look_at}, {NULL, NULL}};
    lua_newtable(L); reg_set(&K_MOBS);
    lua_newtable(L); reg_set(&K_TASKS);
    lua_newtable(L); reg_set(&K_ORIG);
    lua_getglobal(L, "sc");
    lua_newtable(L);
    for (const luaL_Reg *r = AI_F; r->name; r++) { lua_pushcfunction(L, r->func); lua_setfield(L, -2, r->name); }
    lua_setfield(L, -2, "ai");
    lua_getfield(L, -1, "entities");
    reg_get(&K_ORIG);
    lua_getfield(L, -2, "register");
    lua_setfield(L, -2, "entity_register");
    lua_pop(L, 1);
    lua_pushcfunction(L, l_entity_register);
    lua_setfield(L, -2, "register");
    lua_pop(L, 2);
    g_mods_lua_entity_created_hook = lua_mob_created;
    g_mods_entity_render_hook = lua_mob_renderer;
    ModDrawHooks h;
    memset(&h, 0, sizeof h);
    h.frame = mob_frame;
    mods_draw_hooks(&h);
}

void modlua_mob_lifecycle(const char *phase) {
    if (strcmp(phase, "ready")) return;
    for (int i = 0; i < g_model_count; i++) g_models[i]->etype = entity_type_by_name(g_models[i]->type);
}

void modlua_mob_close(void) {
    for (int i = 0; i < g_model_count; i++) { free(g_models[i]->boxes); free(g_models[i]); }
    free(g_models);
    g_models = NULL;
    g_model_count = 0;
    free(g_poses);
    g_poses = NULL;
    g_pose_cap = g_pose_count = 0;
    g_pose_world = NULL;
    g_constructing = NULL;
    g_task_live = 0;
    g_mods_lua_entity_created_hook = NULL;
    g_mods_entity_render_hook = NULL;
}

#endif /* SC_HAVE_LUA */
