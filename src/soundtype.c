/* soundtype.c - SoundType table (volume, pitch and sound event names per block sound type). */
#include "block.h"

typedef struct { float volume, pitch; const char *brk, *step, *place, *hit, *fall; } SoundTypeDef;

#define ST(v, p, n) {v, p, "block." n ".break", "block." n ".step", "block." n ".place", "block." n ".hit", "block." n ".fall"}
static const SoundTypeDef TYPES[SOUND_COUNT] = {
    [SOUND_WOOD] = ST(1.0f, 1.0f, "wood"),
    [SOUND_GROUND] = ST(1.0f, 1.0f, "gravel"),
    [SOUND_PLANT] = ST(1.0f, 1.0f, "grass"),
    [SOUND_STONE] = ST(1.0f, 1.0f, "stone"),
    [SOUND_METAL] = ST(1.0f, 1.5f, "metal"),
    [SOUND_GLASS] = ST(1.0f, 1.0f, "glass"),
    [SOUND_CLOTH] = ST(1.0f, 1.0f, "cloth"),
    [SOUND_SAND] = ST(1.0f, 1.0f, "sand"),
    [SOUND_SNOW] = ST(1.0f, 1.0f, "snow"),
    [SOUND_LADDER] = ST(1.0f, 1.0f, "ladder"),
    [SOUND_ANVIL] = ST(0.3f, 1.0f, "anvil"),
    [SOUND_SLIME] = ST(1.0f, 1.0f, "slime"),
};

static const SoundTypeDef *get(SoundTypeId t) { return &TYPES[(unsigned)t < SOUND_COUNT ? t : SOUND_STONE]; }
float sound_type_volume(SoundTypeId t) { return get(t)->volume; }
float sound_type_pitch(SoundTypeId t) { return get(t)->pitch; }
const char *sound_type_break(SoundTypeId t) { return get(t)->brk; }
const char *sound_type_step(SoundTypeId t) { return get(t)->step; }
const char *sound_type_place(SoundTypeId t) { return get(t)->place; }
const char *sound_type_hit(SoundTypeId t) { return get(t)->hit; }
const char *sound_type_fall(SoundTypeId t) { return get(t)->fall; }
