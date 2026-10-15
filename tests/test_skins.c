/* test_skins.c - headless checks for src/skins.c: DefaultPlayerSkin (UUID.hashCode & 1, Alex for the offline "Player"
 * profile), the skull owner rule (Id, else the offline UUID of the name), MinecraftProfileTexture.getHash,
 * YggdrasilMinecraftSessionService.isWhitelistedDomain, ImageBufferDownload.parseUserSkin on a legacy 64x32 skin, and
 * that an unsigned "textures" property is refused (getTextures with requireSecure).
 * Expected values were worked out from the Java: java.util.UUID.hashCode and UUID.nameUUIDFromBytes.
 * Usage: test_skins   (built and run by ../runtests.sh skins, linking every object like the other suites) */
#include "../src/skins.h"
#include "../src/util.h"
#include "../src/net.h"
#include "../src/assets.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, passes;
#define CHECK(what, cond, ...) do { int ok_ = (cond); printf("%-60s %s  ", what, ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
    if (ok_) passes++; else fails++; } while (0)

static void parse_uuid(const char *s, int64_t *most, int64_t *least) {
    uint64_t v[2] = {0, 0};
    int n = 0;
    for (; *s && n < 32; s++) {
        int c = (unsigned char)*s, x;
        if (c >= '0' && c <= '9') x = c - '0';
        else if (c >= 'a' && c <= 'f') x = c - 'a' + 10;
        else continue;
        v[n / 16] = v[n / 16] << 4 | (uint64_t)x;
        n++;
    }
    *most = (int64_t)v[0];
    *least = (int64_t)v[1];
}

static void test_default_skin(void) {
    static const struct { const char *uuid; int slim; } T[] = {
        {"a01e3843-e521-3998-958a-f459800e4d11", 1},   /* the offline profile "Player" */
        {"069a79f4-44e9-4726-a5be-fca90e38aaf5", 0},
        {"853c80ef-3c37-49fd-aa49-938b674adae6", 1},
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        int64_t m, l;
        parse_uuid(T[i].uuid, &m, &l);
        char what[96];
        snprintf(what, sizeof what, "DefaultPlayerSkin %s", T[i].uuid);
        CHECK(what, skins_default_slim(m, l) == T[i].slim && !strcmp(skins_default(m, l), T[i].slim ? "textures/entity/alex.png" : "textures/entity/steve.png"),
              "%s", skins_default(m, l));
    }
}

static void test_skull_owner(void) {
    /* a bare name: getOfflineUUID - Notch b50ad385-829d-3141-a216-7e7d7539ba7f (even), jeb_ a762f560-... (odd) */
    Nbt *notch = nbt_new(TAG_STRING, "SkullOwner");
    notch->str = xstrdup("Notch");
    CHECK("skull owner \"Notch\" (offline UUID)", !strcmp(skins_for_owner(notch), "textures/entity/steve.png"), "%s", skins_for_owner(notch));
    nbt_free(notch);
    Nbt *jeb = nbt_new(TAG_COMPOUND, "Owner");
    nbt_set_string(jeb, "Name", "jeb_");
    CHECK("skull owner {Name:jeb_} (offline UUID)", !strcmp(skins_for_owner(jeb), "textures/entity/alex.png"), "%s", skins_for_owner(jeb));
    nbt_set_string(jeb, "Id", "069a79f4-44e9-4726-a5be-fca90e38aaf5");
    CHECK("skull owner with an Id uses the Id", !strcmp(skins_for_owner(jeb), "textures/entity/steve.png"), "%s", skins_for_owner(jeb));
    nbt_free(jeb);
    CHECK("skull without an owner", !strcmp(skins_for_owner(NULL), "textures/entity/steve.png"), "%s", skins_for_owner(NULL));
}

static void test_urls(void) {
    char h[72];
    skins_texture_hash("http://textures.minecraft.net/texture/3b60a1f6d562f52aaebbf1434f1de147933a3affe0e764fa49ea057536623cd3", h);
    CHECK("getHash: the URL's base name", !strcmp(h, "3b60a1f6d562f52aaebbf1434f1de147933a3affe0e764fa49ea057536623cd3"), "%s", h);
    skins_texture_hash("http://example.mojang.com/skins/abc.png", h);
    CHECK("getHash drops the extension", !strcmp(h, "abc"), "%s", h);
    CHECK("textures.minecraft.net is whitelisted", skins_url_whitelisted("http://textures.minecraft.net/texture/ab"), "-");
    CHECK("x.mojang.com is whitelisted", skins_url_whitelisted("https://x.mojang.com/a.png"), "-");
    CHECK("evil.com is not", !skins_url_whitelisted("http://evil.com/texture/ab"), "-");
    CHECK("minecraft.net.evil.com is not", !skins_url_whitelisted("http://minecraft.net.evil.com/a"), "-");
}

static void test_parse_user_skin(void) {
    uint8_t *src = xcalloc(64 * 32, 4);
    /* a legacy skin: everything opaque, the hat area too, a marked texel at (4, 16) and (44, 16) */
    for (int i = 0; i < 64 * 32; i++) { src[i * 4] = 10; src[i * 4 + 1] = 20; src[i * 4 + 2] = 30; src[i * 4 + 3] = 255; }
    uint8_t *p = &src[(16 * 64 + 4) * 4];
    p[0] = 200; p[1] = 100; p[2] = 50;
    p = &src[(16 * 64 + 44) * 4];
    p[0] = 1; p[1] = 2; p[2] = 3;
    src[(0 * 64 + 0) * 4 + 3] = 0;   /* a transparent texel in the base head */
    uint8_t *out = skins_parse_user_skin(src, 64, 32);
    const uint8_t *q = &out[(48 * 64 + 23) * 4];   /* drawImage(24,48,20,52 <- 4,16,8,20): mirrored, x 4 -> 23 */
    CHECK("legacy leg copy is mirrored", q[0] == 200 && q[1] == 100 && q[2] == 50 && q[3] == 255, "%d %d %d %d", q[0], q[1], q[2], q[3]);
    q = &out[(48 * 64 + 39) * 4];                    /* drawImage(40,48,36,52 <- 44,16,48,20): x 44 -> 39 */
    CHECK("legacy arm copy is mirrored", q[0] == 1 && q[1] == 2 && q[2] == 3, "%d %d %d", q[0], q[1], q[2]);
    CHECK("base layer made opaque", out[3] == 255, "%d", out[3]);
    CHECK("an all-opaque legacy hat is cleared", out[(0 * 64 + 40) * 4 + 3] == 0, "%d", out[(0 * 64 + 40) * 4 + 3]);
    CHECK("the unused lower-left area stays transparent", out[(60 * 64 + 2) * 4 + 3] == 0, "%d", out[(60 * 64 + 2) * 4 + 3]);
    free(out);
    /* a legacy hat with transparency is left alone */
    src[(4 * 64 + 40) * 4 + 3] = 0;
    out = skins_parse_user_skin(src, 64, 32);
    CHECK("a legacy hat with a hole keeps its alpha", out[(0 * 64 + 41) * 4 + 3] == 255 && out[(4 * 64 + 40) * 4 + 3] == 0,
          "%d %d", out[(0 * 64 + 41) * 4 + 3], out[(4 * 64 + 40) * 4 + 3]);
    free(out);
    free(src);
}

static void test_property(void) {
    char hashes[3][72];
    uint8_t slim = 0, u[16] = {0};
    /* {"profileId":"00000000000000000000000000000000","textures":{"SKIN":{"url":"http://textures.minecraft.net/texture/ab"}}} */
    const char *value = "eyJwcm9maWxlSWQiOiIwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMCIsInRleHR1cmVzIjp7IlNLSU4iOnsidXJsIjoiaHR0cDovL3RleHR1cmVzLm1pbmVjcmFmdC5uZXQvdGV4dHVyZS9hYiJ9fX0=";
    CHECK("an unsigned textures property is refused", !skins_parse_property(value, NULL, u, hashes, &slim) && !hashes[0][0], "%s", hashes[0]);
    CHECK("a bad signature is refused", !skins_parse_property(value, "AAAA", u, hashes, &slim) && !hashes[0][0], "%s", hashes[0]);
}

static int hexval(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

/* Property.isSignatureValid against a 1024-bit key (e 65537) made for this test: the signature is EMSA-PKCS1-v1_5 over
 * SHA-1 of the value, raised to the private exponent outside the client */
static void test_signature(void) {
    static const char *N = "967777a4a7aac2ce972cf0db09c13177aa46db0593898ad10a761bd9bb1265b3aec193ffc439ecdf7f6dc6d53f6bf035"
                           "a18e0bed065ae6e4457abe15e1b9b5fcba178233b399c0b824fe98d586502b924b5552774fd67aaca05dadf3aa0929"
                           "fbb19fcfd988111376aec87a5792ae3809814f1719c370e75616eb29cb4ee5b1f3";
    static const char *SIG = "R68s+u4uuPqelciXzNvdOBd3qt6TAAv9uAqDGY/bMI5La70tSbZecO0kk2ITvPU3SoK81fQYdITFYvL+zY2lmUJAqk1CpbB"
                             "g0ioo7fCzyOKy8jvqRq8np8zasLG9a11Xi9zT48oDxj5ItD97GVSEFC+tqIRtNI/mlyFwBeW43Qk=";
    static const char *VALUE = "eyJwcm9maWxlSWQiOiIwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMCJ9";
    uint8_t n[128], e[3] = {1, 0, 1};
    for (int i = 0; i < 128; i++) n[i] = (uint8_t)(hexval(N[2 * i]) << 4 | hexval(N[2 * i + 1]));
    RsaKey k;
    CHECK("test key", rsa_key_set(&k, n, sizeof n, e, sizeof e) == 0, "-");
    CHECK("a good SHA1withRSA signature verifies", skins_signature_valid(&k, VALUE, SIG), "-");
    CHECK("the same signature over other bytes does not", !skins_signature_valid(&k, "eyJ4IjoxfQ==", SIG), "-");
    char bad[256];
    snprintf(bad, sizeof bad, "%s", SIG);
    bad[5] = bad[5] == 'A' ? 'B' : 'A';
    CHECK("a changed signature does not", !skins_signature_valid(&k, VALUE, bad), "-");
}

int main(int argc, char **argv) {
    test_signature();
    /* the real key, from the launcher's authlib jar under the root (runtests passes ".." from build/) */
    assets_init(argc > 1 ? argv[1] : "..");
    CHECK("yggdrasil_session_pubkey.der from authlib", skins_session_key_ok(), "%s", assets_root() ? assets_root() : "(no root)");
    test_default_skin();
    test_skull_owner();
    test_urls();
    test_parse_user_skin();
    test_property();
    printf("%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
