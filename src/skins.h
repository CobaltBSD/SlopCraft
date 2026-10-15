/* skins.h - player skins and capes: DefaultPlayerSkin, SkinManager, NetworkPlayerInfo's textures,
 * ImageBufferDownload and the cache side of ThreadDownloadImageData. */
#ifndef SC_SKINS_H
#define SC_SKINS_H

#include <stdint.h>
#include "entity.h"
#include "util.h"
#include "net.h"      /* RsaKey */

/* What AbstractClientPlayer answers for a player entity */
typedef struct PlayerSkin {
    const char *skin;      /* getLocationSkin: a texture path for tex_bind */
    int slim;              /* getSkinType() == "slim": ModelPlayer with small arms */
    const char *cape;      /* getLocationCape, NULL when none is loaded */
    const char *elytra;    /* getLocationElytra, NULL when none is loaded */
    int has_info;          /* hasPlayerInfo / isPlayerInfoSet: a tab list entry for the entity's UUID */
} PlayerSkin;

/* NetworkPlayerInfo's textures from a "textures" profile property (SkinManager.loadProfileTextures with
 * requireSecure: the signature is checked against yggdrasil_session_pubkey.der from authlib, the payload must name
 * the same profile and every URL must be on a Mojang domain). hashes[0..2] get the SKIN / CAPE / ELYTRA texture
 * hashes ("" when absent), *slim the SKIN's model metadata. Returns 0 when the property is refused. */
int  skins_parse_property(const char *value, const char *signature, const uint8_t profile_uuid[16],
                          char hashes[3][72], uint8_t *slim);

void skins_for_entity(const Entity *e, PlayerSkin *out);
/* DefaultPlayerSkin.getDefaultSkin / isSlimSkin for a UUID */
const char *skins_default(int64_t most, int64_t least);
int  skins_default_slim(int64_t most, int64_t least);
/* TileEntitySkullRenderer: a player head's skin from its owner profile (a compound with Name / Id / Properties, or a
 * bare name string as an item's SkullOwner may be) */
const char *skins_for_owner(const Nbt *owner);

/* EnumPlayerModelParts bits of EntityPlayer.isWearing */
enum { SKIN_PART_CAPE, SKIN_PART_JACKET, SKIN_PART_LEFT_SLEEVE, SKIN_PART_RIGHT_SLEEVE, SKIN_PART_LEFT_PANTS,
       SKIN_PART_RIGHT_PANTS, SKIN_PART_HAT };
int  skins_wearing(const Entity *e, int part);
const char *skins_for_uuid(const uint8_t uuid[16]);         /* a player list entry's getLocationSkin */
Entity *skins_player_by_uuid(World *w, const uint8_t uuid[16]);   /* World.getPlayerEntityByUUID */
const char *skins_legacy_for_name(const char *name);       /* AbstractClientPlayer.getDownloadImageSkin's fallback */

/* the pieces the tests check on their own */
void skins_texture_hash(const char *url, char out[72]);              /* MinecraftProfileTexture.getHash */
int  skins_url_whitelisted(const char *url);                         /* isWhitelistedDomain */
uint8_t *skins_parse_user_skin(const uint8_t *rgba, int w, int h);   /* ImageBufferDownload.parseUserSkin, 64x64 */
int  skins_session_key_ok(void);                                      /* the authlib session key loaded */
int  skins_signature_valid(const RsaKey *key, const char *value, const char *signature_b64);   /* SHA1withRSA */

#endif
