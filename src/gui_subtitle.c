/* gui_subtitle.c - GuiSubtitleOverlay: the "Show Subtitles" box in the bottom right corner.
 *
 * While the option is on the overlay is registered as a sound listener (sound.c, SoundManager.addListener). Every
 * played sound event with a "subtitle" key in sounds.json adds a line, or refreshes the line with the same text
 * (new position, timer restarted). Lines live 3 s, fade from white (255) to grey (75), are stacked upwards from
 * 30 px above the bottom edge in insertion order, share one box width (widest line + "<", ">" and two spaces),
 * and get a "<" or ">" arrow for sounds to the left / right unless the sound is in front of the player
 * (-look . dir > 0.5, the vanilla condition). */
#include "gui.h"
#include "sound.h"
#include "textures.h"
#include <math.h>
#include <string.h>

#define SUB_MAX 64

typedef struct {
    char text[256];
    double start_ms;
    double x, y, z;
} Subtitle;

static Subtitle g_subs[SUB_MAX];
static int g_sub_count;
static int g_enabled;

static double now_ms(void) { return plat_time() * 1000.0; }

void gui_subtitles_sound_played(const char *subtitle_key, double x, double y, double z) {
    if (!subtitle_key) return;
    /* TextComponentTranslation(subtitle).getFormattedText() */
    const char *text = i18n(subtitle_key);
    for (int i = 0; i < g_sub_count; i++) {
        if (strcmp(g_subs[i].text, text)) continue;
        g_subs[i].x = x; g_subs[i].y = y; g_subs[i].z = z;   /* Subtitle.refresh */
        g_subs[i].start_ms = now_ms();
        return;
    }
    if (g_sub_count == SUB_MAX) {   /* a list in vanilla; drop the oldest instead of growing without bound */
        memmove(g_subs, g_subs + 1, sizeof(Subtitle) * (SUB_MAX - 1));
        g_sub_count--;
    }
    Subtitle *s = &g_subs[g_sub_count++];
    snprintf(s->text, sizeof s->text, "%s", text);
    s->x = x; s->y = y; s->z = z;
    s->start_ms = now_ms();
}

int gui_subtitles_count(void) { return g_sub_count; }

static void listener(void *ctx, const char *event, const char *subtitle_key, float x, float y, float z, float volume,
                     int positional) {
    (void)ctx; (void)event;
    /* a client only hears the world sounds the server sends it: PlayerList.sendToAllNearExcept within 16 blocks
     * (16 * volume above 1). The integrated world here reports every sound, so the range is applied before the
     * subtitle is added. */
    if (positional && g_game.player) {
        const Entity *e = &g_game.player->e;
        double r = volume > 1.0f ? 16.0 * (double)volume : 16.0;
        double dx = (double)x - e->posX, dy = (double)y - e->posY, dz = (double)z - e->posZ;
        if (dx * dx + dy * dy + dz * dz >= r * r) return;
    }
    gui_subtitles_sound_played(subtitle_key, x, y, z);
}

typedef struct { double x, y, z; } V3;
static V3 v3(double x, double y, double z) { V3 v = {x, y, z}; return v; }
/* Vec3d.rotatePitch / rotateYaw */
static V3 rot_pitch(V3 v, float a) {
    float c = cosf(a), s = sinf(a);
    return v3(v.x, v.y * (double)c + v.z * (double)s, v.z * (double)c - v.y * (double)s);
}
static V3 rot_yaw(V3 v, float a) {
    float c = cosf(a), s = sinf(a);
    return v3(v.x * (double)c + v.z * (double)s, v.y, v.z * (double)c - v.x * (double)s);
}
static double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

/* GuiSubtitleOverlay.renderSubtitles */
void gui_subtitles_draw(Game *g) {
    if (!g_enabled && g_options.show_subtitles) {
        sound_add_listener(listener, NULL);
        g_enabled = 1;
    } else if (g_enabled && !g_options.show_subtitles) {
        sound_remove_listener(listener, NULL);
        g_enabled = 0;
    }
    if (!g_enabled || !g_sub_count || !g->player) return;
    const Entity *e = &g->player->e;
    V3 eye = v3(e->posX, e->posY + (double)e->eyeHeight, e->posZ);
    const float rad = (float)M_PI / 180.0f;
    V3 look = rot_yaw(rot_pitch(v3(0, 0, -1), -e->rotationPitch * rad), -e->rotationYaw * rad);
    V3 up = rot_yaw(rot_pitch(v3(0, 1, 0), -e->rotationPitch * rad), -e->rotationYaw * rad);
    V3 side = v3(look.y * up.z - look.z * up.y, look.z * up.x - look.x * up.z, look.x * up.y - look.y * up.x);
    double now = now_ms();
    int width = 0, n = 0;
    for (int i = 0; i < g_sub_count; i++) {
        if (g_subs[i].start_ms + 3000.0 <= now) continue;   /* iterator.remove() */
        g_subs[n++] = g_subs[i];
        int w = font_width(g_subs[n - 1].text);
        if (w > width) width = w;
    }
    g_sub_count = n;
    if (!n) return;
    width += font_width("<") + font_width(" ") + font_width(">") + font_width(" ");
    glPushMatrix();
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    for (int i = 0; i < n; i++) {
        const Subtitle *s = &g_subs[i];
        V3 d = v3(s->x - eye.x, s->y - eye.y, s->z - eye.z);
        double len = sqrt(dot(d, d));
        d = len < 1.0E-4 ? v3(0, 0, 0) : v3(d.x / len, d.y / len, d.z / len);   /* Vec3d.normalize */
        double side_d = -dot(side, d), front = -dot(look, d);
        int ahead = front > 0.5;
        int half = width / 2, fh = FONT_HEIGHT, hh = fh / 2;
        int tw = font_width(s->text);
        /* MathHelper.clampedLerp(255, 75, age / 3000) */
        float t = (float)(now - s->start_ms) / 3000.0f;
        double lerp = t < 0.0f ? 255.0 : t > 1.0f ? 75.0 : 255.0 + (75.0 - 255.0) * (double)t;
        int grey = (int)floor(lerp);
        uint32_t col = (uint32_t)(grey << 16 | grey << 8 | grey) | 0xFF000000u;
        glPushMatrix();
        glTranslatef((float)g->scaled_width - (float)half - 2.0f, (float)(g->scaled_height - 30) - (float)(i * (fh + 1)), 0.0f);
        gui_draw_rect(-half - 1, -hh - 1, half + 1, hh + 1, 0xCC000000u);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        if (!ahead) {
            if (side_d > 0.0) font_draw(">", (float)(half - font_width(">")), (float)-hh, col);
            else if (side_d < 0.0) font_draw("<", (float)-half, (float)-hh, col);
        }
        font_draw(s->text, (float)(-tw / 2), (float)-hh, col);
        glPopMatrix();
    }
    glDisable(GL_BLEND);
    glPopMatrix();
}
