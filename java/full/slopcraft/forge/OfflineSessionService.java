/* OfflineSessionService - Minecraft.getSessionService / MinecraftServer.getMinecraftSessionService. Vanilla's is
 * Yggdrasil's, which asks Mojang's authentication and session servers; SlopCraft never asks them (DESIGN.md: Mojang
 * authentication is one of the exceptions), so this one answers from the profile in hand: a profile's textures are
 * read from its own "textures" property, as Yggdrasil reads them when it need not check the signature, and nothing
 * fills a profile it does not already have. [fgmisc] */
package slopcraft.forge;

import com.mojang.authlib.GameProfile;
import com.mojang.authlib.minecraft.MinecraftProfileTexture;
import com.mojang.authlib.minecraft.MinecraftSessionService;
import com.mojang.authlib.properties.Property;

public final class OfflineSessionService implements MinecraftSessionService {
    public static final OfflineSessionService INSTANCE = new OfflineSessionService();

    private OfflineSessionService() {}

    /** joining a server through Mojang's session server: offline, never done (an offline-mode server does not ask) */
    @Override public void joinServer(GameProfile profile, String authenticationToken, String serverId)
        throws com.mojang.authlib.exceptions.AuthenticationException {
        throw new com.mojang.authlib.exceptions.AuthenticationUnavailableException("offline: Mojang's session server is not asked");
    }

    /** an online-mode server's check of a joining player: offline, nobody is verified */
    @Override public GameProfile hasJoinedServer(GameProfile user, String serverId, java.net.InetAddress address) { return null; }

    /** the profile's own "textures" property, decoded (signature not checked, as requireSecure false) */
    @Override public java.util.Map<MinecraftProfileTexture.Type, MinecraftProfileTexture> getTextures(GameProfile profile, boolean requireSecure) {
        java.util.Map<MinecraftProfileTexture.Type, MinecraftProfileTexture> out = new java.util.HashMap<>();
        if (profile == null || requireSecure) return out;
        Property p = null;
        for (Property q : profile.getProperties().get("textures")) { p = q; break; }
        if (p == null) return out;
        try {
            String json = new String(java.util.Base64.getDecoder().decode(p.getValue()), java.nio.charset.StandardCharsets.UTF_8);
            com.google.gson.JsonObject root = new com.google.gson.JsonParser().parse(json).getAsJsonObject();
            com.google.gson.JsonObject textures = root.has("textures") ? root.getAsJsonObject("textures") : null;
            if (textures == null) return out;
            for (MinecraftProfileTexture.Type t : MinecraftProfileTexture.Type.values()) {
                if (!textures.has(t.name())) continue;
                com.google.gson.JsonObject o = textures.getAsJsonObject(t.name());
                java.util.Map<String, String> meta = null;
                if (o.has("metadata")) {
                    meta = new java.util.HashMap<>();
                    for (java.util.Map.Entry<String, com.google.gson.JsonElement> e : o.getAsJsonObject("metadata").entrySet()) meta.put(e.getKey(), e.getValue().getAsString());
                }
                out.put(t, new MinecraftProfileTexture(o.get("url").getAsString(), meta));
            }
        } catch (RuntimeException e) {
            Host.log(1, "forge: a profile's textures could not be read: " + e);
        }
        return out;
    }

    /** filling a profile from Mojang's session server: offline, the profile as it is */
    @Override public GameProfile fillProfileProperties(GameProfile profile, boolean requireSecure) { return profile; }
}
