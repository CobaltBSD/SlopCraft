/* portal.h - seamless portals and gravity regions: the non-Euclidean geometry a Lua mod builds with sc.portals and
 * sc.regions (mod_lua_portal.c; the manual, ch. 19 "Non-Euclidean space", and ch. 11 "Portals").
 *
 * A portal is a rectangle in a world - its ENTRANCE, an oriented frame (centre o, right r, up u, normal n) and two
 * half sizes - and an EXIT frame somewhere else, in the same world or in another dimension's (INTO ANOTHER
 * DIMENSION, below). What lies behind the entrance is what lies in
 * front of the exit: an entity whose eye (a player's) or centre (anything else) passes through the rectangle from
 * the front (the side n points to) to the back is moved by the portal's transform T, a rotation and a translation
 * and optionally a uniform scale, which takes the entrance's back half-space onto the exit's front half-space:
 *
 *     entrance-local (x, y, z) = (r.(p-o), u.(p-o), n.(p-o))  ->  exit point o' + s(-x r' + y u' - z n')
 *
 * (a half turn about the up axis, so that walking into the entrance facing -n you come out of the exit facing +n').
 * A mirror is a portal onto itself with a reflection in place of that turn. Looking at the entrance's front, the
 * renderer (render_portal.c) draws the world as seen from T(camera) instead, clipped to the rectangle; a portal is
 * one-sided, so a doorway that leads somewhere from both sides is two portals, each the other's exit (a pair).
 *
 * A region is a box with a gravity multiplier (1 vanilla, 0 none, -1 upside down) and the camera roll the players
 * in it see; inside one the engine scales and turns the gravity of the entities that fall.
 *
 * The sets live with their World (World.portals): the server's worlds hold what the mods made, saved in
 * <world>/data/slopcraft_portals.dat (nothing vanilla reads); a client's world holds what its server sent over the
 * SC|portal channel. Every engine hook is a function pointer that stays NULL until the first portal or region is
 * made in this process, so without one nothing anywhere costs more than a NULL test, and nothing is drawn, saved
 * or sent.
 *
 * INTO ANOTHER DIMENSION. A portal whose exit is in another dimension's world (cross, out_dim) is the same rectangle
 * and the same transform; its link, if it has one, names a portal of that other world. What differs is who does
 * what. Crossing: a client does not carry its player through (it has no other world to put it in) - the server,
 * handed the move that passed the entrance, changes the player's dimension as a vanilla portal does, but to exactly
 * where the transform puts it, with the look and the motion it had (server_players.c's sv_portal_transfer_player),
 * and tells the client first (SC|ptravel) so that a SlopCraft client changes worlds without the loading screen; any
 * other entity is copied into the other world there (sv_portal_transfer_entity). Seeing: the client holds one world,
 * so the view is not live - it is the view of the far side taken the last time the player was near the exit there,
 * which the server makes possible by sending with each world's set the exits in it of the portals of its other
 * worlds (PortalIncoming, the extension at the end of the SC|portal message); render_portal.c says how it is shown. */
#ifndef SC_PORTAL_H
#define SC_PORTAL_H

#include <stddef.h>
#include <stdint.h>

struct World;
struct Entity;
struct Nbt;
struct ServerPlayer;
struct Game;
struct Player;
struct Nbt;

enum {
    PORTAL_VISIBLE   = 1,     /* drawn: the far side is seen through it (else it is invisible and only moves things) */
    PORTAL_CROSSABLE = 2,     /* moves players through it */
    PORTAL_ENTITIES  = 4,     /* moves every other entity through it too (items, mobs, arrows that move) */
    PORTAL_MIRROR    = 8,     /* a mirror: the exit is the entrance itself, reflected (never crossed) */
    PORTAL_DEFAULT   = PORTAL_VISIBLE | PORTAL_CROSSABLE | PORTAL_ENTITIES
};

typedef struct PortalFrame { double o[3], r[3], u[3], n[3]; } PortalFrame;   /* r, u, n orthonormal, r x u = n */

typedef struct Portal {
    int id;                   /* > 0, unique in its world's set */
    int link;                 /* the portal whose entrance is this one's exit (a pair's other half), 0 none */
    int flags;                /* PORTAL_* */
    int depth;                /* how many portals deep a view through this one may go (1: no portal seen in it) */
    PortalFrame in, out;      /* entrance and exit */
    double hw, hh;            /* half the width (along r) and height (along u) of the entrance */
    double scale;             /* exit size over entrance size */
    float tint[4];            /* the colour seen at the last level of a recursive view (and a mirror's backing) */
    char tag[48];             /* the mod's own name for it */
    /* the exit in another dimension's world: cross set, out_dim that dimension (0 / anything: the portal's own world,
     * which is what a zeroed definition means) */
    int cross, out_dim;
    /* derived (portal_compute): x' = a x + t, and its inverse */
    double a[9], t[3], ai[9], ti[3];
} Portal;

typedef struct GravRegion {
    int id;
    double min[3], max[3];    /* block coordinates, max exclusive */
    double gravity;           /* multiplier of every falling entity's gravity inside: 1 vanilla, -1 upside down */
    float roll;               /* the camera roll (degrees) a player inside sees; NAN: 180 when gravity < 0, else 0 */
    char tag[48];
} GravRegion;

/* a client's: the exit, in this world, of a portal whose entrance is in another dimension (src_dim, id there) - where
 * the view of this world through that portal is captured (render_portal.c). hw, hh: the exit's half sizes; scale:
 * the portal's (exit over entrance) */
typedef struct PortalIncoming { int id, src_dim; PortalFrame out; double hw, hh, scale; } PortalIncoming;

typedef struct PortalSet {
    Portal *p; int n, cap;
    GravRegion *g; int ng, gcap;
    PortalIncoming *inc; int ninc;   /* a client's: the exits here of portals elsewhere (SC|portal's extension) */
    int next_id;
    unsigned gen;             /* bumped on every change (render caches, sync) */
    int dirty;                /* changed since it was last saved */
} PortalSet;

/* ---- maths (portal.c) */
void portal_frame_make(PortalFrame *f, const double o[3], const double n[3], const double up[3]);   /* orthonormalised */
void portal_compute(Portal *p);                                   /* a, t and the inverse from the frames */
void portal_point(const Portal *p, const double in[3], double out[3]);       /* T */
void portal_point_inv(const Portal *p, const double in[3], double out[3]);   /* T^-1 */
void portal_dir(const Portal *p, const double in[3], double out[3]);         /* the linear part of T */
void portal_dir_inv(const Portal *p, const double in[3], double out[3]);
/* the fraction of a->b where it passes through the entrance's rectangle from the front to the back, or -1 */
double portal_segment_cross(const Portal *p, const double a[3], const double b[3]);
/* the entity's state (position, last-tick and previous positions, look, body and head yaw, motion, the arm's lag)
 * moved by T (inverse: T^-1), anchored at its eye (players) or centre (anything else) so that point is continuous */
void portal_move_entity(struct Entity *e, const Portal *p, int inverse);
/* a look (yaw, pitch in degrees, Minecraft's convention) through the linear part of T (or T^-1) */
void portal_look(const Portal *p, int inverse, float *yaw, float *pitch);

/* ---- a world's set */
PortalSet *portal_set(struct World *w, int create);
Portal *portal_find(struct World *w, int id);
int  portal_add(struct World *w, const Portal *def);              /* the new id, 0 when the set is full */
int  portal_remove(struct World *w, int id);
void portal_touch(struct World *w);                               /* after a change: recompute, sync, mark to save */
GravRegion *portal_region_find(struct World *w, int id);
int  portal_region_add(struct World *w, const GravRegion *def);
int  portal_region_remove(struct World *w, int id);
GravRegion *portal_region_at(struct World *w, double x, double y, double z);
void portal_world_free(struct World *w);
void portal_clear(struct World *w);

/* ---- persistence: <dir>/data/slopcraft_portals.dat (an NBT compound, gzipped) */
void portal_save(struct World *w);                                /* only when there is something (or was) */
void portal_load(struct World *w);
struct Nbt *portal_to_nbt(const PortalSet *s);
void portal_from_nbt(struct World *w, const struct Nbt *root);

/* ---- the network: SC|portal, the whole set of a world (server -> client) */
#define PORTAL_CHANNEL "SC|portal"
uint8_t *portal_encode(const PortalSet *s, int dimension, size_t *len);
/* the same with the exits in this world of the server's portals in other dimensions (the incoming list) */
uint8_t *portal_encode_incoming(const PortalSet *s, int dimension, const PortalIncoming *inc, int ninc, size_t *len);
/* where an entity's anchor point and state go through p: feet position, look, motion (cross-dimension crossings) */
void portal_carry(const Portal *p, const struct Entity *e, const double anchor[3], double feet[3], float *yaw,
                  float *pitch, double motion[3]);
/* bumped on every change of any world's set (the server's resend) */
extern unsigned g_portal_gen_all;
int  portal_decode(struct World *w, const uint8_t *data, size_t len);   /* 0 on a malformed message */

/* ---- the engine's side: portal_init at start-up (game.c, server_main.c) sets the hooks that read a save's portals
 * and the SC|portal channel; the first portal set made in the process (portal_set with create) installs the rest -
 * the crossing in entity_move, the server's movement check, the client's copies of the server's moves, the gravity
 * of the regions, and the server tick that keeps every client's copy of its world's set current */
void portal_init(void);
void portal_hooks_install(void);
extern int g_portal_hooks_on;
/* the gravity multiplier at the entity (1 outside every region) and the camera roll a player there sees (0 none) */
double portal_gravity(struct Entity *e);
float  portal_roll_at(struct World *w, double x, double y, double z);
/* the crossing event's sink, set by the Lua API (mod_lua_portal.c: sc.on("portal_cross")); the server's crossings */
/* (dim: the dimension the portal is in - the entity's own, but for a portal into another dimension, which it has
 * left by then) */
extern void (*g_portal_cross_event)(struct Entity *e, int portal, int dim, const double from[3]);
/* SC|portal's reader in net_client.c */
extern void (*g_portal_payload_hook)(const uint8_t *data, size_t len);
/* set by SC|ptravel (net_client.c): the next world change is a portal's, shown without a loading screen */
extern int g_net_quiet_world_change;
/* counts the games joined (net_client.c's SPacketJoinGame): what a client keeps of one server's portals ends there */
extern unsigned g_net_join_serial;
/* counts the SC|portal messages this client took in */
extern unsigned g_portal_client_sets;
/* the client's own player went through p, a portal of dimension dim into another one: the server will send it there
 * (render_portal.c covers the frames until it has) */
extern void (*g_portal_transit_hook)(const Portal *p, int dim);

/* ---- drawing (render_portal.c; installed with the hooks above, NULL before): game.c's world pass calls these - the
 * views of the portals in sight, each one more pass of the world from the camera the portal puts there (pass_fn,
 * render_world_pass itself), before anything is drawn; the narrower frustum of such a pass (render.h); what is half through a
 * portal drawn on its other side, after the entities; the views drawn in the portals' outlines, after the opaque
 * world */
struct Game;
void render_portal_install(void);
extern void (*g_portal_views_hook)(struct Game *g, float partial, int pass, void (*pass_fn)(struct Game *, float, int));
extern void (*g_portal_ghosts_hook)(float partial);
extern void (*g_portal_composite_hook)(float partial);

#endif
