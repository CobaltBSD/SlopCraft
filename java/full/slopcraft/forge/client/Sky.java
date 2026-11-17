/* Sky - a Forge mod's sky, fog and weather, for the engine's world renderer (src/mods_sky.c, src/forge/forge_ext.c).
 *
 * What vanilla's EntityRenderer and RenderGlobal ask the client world's WorldProvider every frame, the engine asks
 * here for a dimension whose provider is a mod's (frame): its sky colour (getSkyColor), its fog colour for the sun's
 * angle (getFogColor, calculateCelestialAngle), its sunrise glow, star brightness, cloud height, horizon and void fog,
 * and whether it has a sky, weather or cloud renderer of its own (IRenderHandler), which then draws in place of the
 * engine's, recorded like any of a mod's drawing (render; slopcraft.forge.client.Draw).
 *
 * In every dimension the engine posts Forge's fog events where Forge's EntityRenderer does: FogColors after the fog
 * colour is worked out (fogColors), FogDensity before the fog is set up and RenderFogEvent after (fog) - what a
 * handler sets there through GlStateManager.setFog* becomes the engine's fog. */
package slopcraft.forge.client;

import net.minecraft.block.state.IBlockState;
import net.minecraft.client.Minecraft;
import net.minecraft.entity.Entity;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Vec3d;
import net.minecraft.world.World;
import net.minecraft.world.WorldProvider;
import net.minecraftforge.client.IRenderHandler;
import slopcraft.forge.Host;

public final class Sky {
    private Sky() {}

    static volatile boolean wired;

    /** EntityRenderer / World's vanilla sky and cloud colours at the view entity (render_world.c rw_sky_color_body) */
    static native double[] nSkyColorBody(float partial);
    static native double[] nCloudColorBody(float partial);
    static native void nDimCelestial(int dim, float angle);

    /** a mod provider whose calculateCelestialAngle is the same at every time of day (Twilight Forest's endless
     *  dusk) keeps the sun there: the engine's light and sky follow that angle (Registrar.pushDimension) */
    public static void probeCelestial(int dim, WorldProvider p) {
        if (!wired || p == null) return;
        try {
            float a = p.calculateCelestialAngle(0L, 0.0F);
            for (long t : new long[] {3000L, 6000L, 12000L, 18000L, 23999L})
                if (p.calculateCelestialAngle(t, 0.5F) != a) return;
            if (a >= 0.0F && a <= 1.0F) nDimCelestial(dim, a);
        } catch (Throwable t) { /* vanilla's day */ }
    }

    public static Vec3d skyColorBody(World w, float partial) {
        double[] c = wired ? nSkyColorBody(partial) : null;
        return c == null ? new Vec3d(0.0D, 0.0D, 0.0D) : new Vec3d(c[0], c[1], c[2]);
    }

    public static Vec3d cloudColorBody(World w, float partial) {
        double[] c = wired ? nCloudColorBody(partial) : null;
        return c == null ? new Vec3d(1.0D, 1.0D, 1.0D) : new Vec3d(c[0], c[1], c[2]);
    }

    private static final java.util.Set<String> FAILED = new java.util.HashSet<>();

    private static void failed(String what, Throwable t) {
        if (FAILED.add(what + t.getClass().getName())) {
            Host.log(1, "forge: " + what + " failed: " + t);
            Host.logThrowable(t);
        }
    }

    /* ---- the provider's answers for this frame (mods.h ModSkyFrame) */
    static final int F_SKY = 1, F_WEATHER = 2, F_CLOUDS = 4, F_SUNRISE = 8, F_COLORED = 16, F_SURFACE = 32;

    /** {sky r g b, fog r g b, star brightness, cloud height, flags, sunrise r g b a, celestial angle, horizon,
     *  void fog factor, sun brightness}, or null when the client world is not that dimension */
    static float[] frame(int dim, float partial) {
        Minecraft mc = Minecraft.getMinecraft();
        World w = mc.world;
        if (w == null || w.provider == null || w.provider.getDimension() != dim) return null;
        WorldProvider p = w.provider;
        Entity e = mc.getRenderViewEntity();
        float[] out = new float[18];
        try {
            float angle = w.getCelestialAngle(partial);
            Vec3d sky = e != null ? p.getSkyColor(e, partial) : null;
            if (sky == null) sky = skyColorBody(w, partial);
            Vec3d fog = p.getFogColor(angle, partial);
            float[] sr = p.calcSunriseSunsetColors(angle, partial);
            out[0] = (float) sky.x; out[1] = (float) sky.y; out[2] = (float) sky.z;
            if (fog != null) { out[3] = (float) fog.x; out[4] = (float) fog.y; out[5] = (float) fog.z; }
            out[6] = p.getStarBrightness(partial);
            out[7] = p.getCloudHeight();
            int flags = 0;
            if (p.getSkyRenderer() != null) flags |= F_SKY;
            if (p.getWeatherRenderer() != null) flags |= F_WEATHER;
            if (p.getCloudRenderer() != null) flags |= F_CLOUDS;
            if (sr != null && sr.length >= 4) { flags |= F_SUNRISE; out[9] = sr[0]; out[10] = sr[1]; out[11] = sr[2]; out[12] = sr[3]; }
            if (p.isSkyColored()) flags |= F_COLORED;
            if (p.isSurfaceWorld()) flags |= F_SURFACE;
            out[8] = flags;
            out[13] = angle;
            out[14] = (float) p.getHorizon();
            out[15] = (float) p.getVoidFogYFactor();
            out[16] = p.getSunBrightness(partial);
            out[17] = 1.0F;
        } catch (Throwable t) {
            failed("the sky of dimension " + dim, t);
            return null;
        }
        return out;
    }

    /** WorldProvider.getMusicType of the client's world of that dimension: "event|min delay|max delay", "" for
     *  none, null while the client has no world of it (sound.c asks again) */
    static String music(int dim) {
        World w = Minecraft.getMinecraft().world;
        if (w == null || w.provider == null || w.provider.getDimension() != dim) return null;
        try {
            net.minecraft.client.audio.MusicTicker.MusicType t = w.provider.getMusicType();
            if (t == null || t.getMusicLocation() == null) return "";
            return t.getMusicLocation().getSoundName() + "|" + t.getMinDelay() + "|" + t.getMaxDelay();
        } catch (Throwable t) {
            failed("the music of dimension " + dim, t);
            return "";
        }
    }

    /** IRenderHandler.render of the provider's sky (1), weather (2) or clouds (4), recorded; null when it has none */
    static Object[] render(int what, float partial) {
        Minecraft mc = Minecraft.getMinecraft();
        World w = mc.world;
        if (w == null || w.provider == null) return null;
        IRenderHandler r = what == F_SKY ? w.provider.getSkyRenderer() : what == F_WEATHER ? w.provider.getWeatherRenderer()
                         : what == F_CLOUDS ? w.provider.getCloudRenderer() : null;
        if (r == null) return null;
        // drawn where the engine's sky would be, as it records: its own GL calls among its drawing in their order
        return Draw.recordHere(() -> {
            try { r.render(partial, (net.minecraft.client.multiplayer.WorldClient) w, mc); }
            catch (Throwable t) { failed("the renderer " + r.getClass().getName(), t); }
        });
    }

    private static IBlockState viewState(World w, Entity e, float partial) {
        try {
            double y = e.lastTickPosY + (e.posY - e.lastTickPosY) * partial + e.getEyeHeight();
            double x = e.lastTickPosX + (e.posX - e.lastTickPosX) * partial;
            double z = e.lastTickPosZ + (e.posZ - e.lastTickPosZ) * partial;
            return w.getBlockState(new BlockPos(x, y, z));
        } catch (Throwable t) {
            return net.minecraft.init.Blocks.AIR.getDefaultState();
        }
    }

    /** EntityViewRenderEvent.FogColors: the fog colour as the handlers leave it */
    static float[] fogColors(float partial, float r, float g, float b) {
        Minecraft mc = Minecraft.getMinecraft();
        World w = mc.world;
        Entity e = mc.getRenderViewEntity();
        if (w == null || e == null) return null;
        try {
            net.minecraftforge.client.event.EntityViewRenderEvent.FogColors ev = new net.minecraftforge.client.event.EntityViewRenderEvent.FogColors(
                mc.entityRenderer, e, viewState(w, e, partial), partial, r, g, b);
            net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(ev);
            if (mc.entityRenderer != null) mc.entityRenderer.sc_fogColor(ev.getRed(), ev.getGreen(), ev.getBlue());
            if (ev.getRed() == r && ev.getGreen() == g && ev.getBlue() == b) return null;
            return new float[] {ev.getRed(), ev.getGreen(), ev.getBlue()};
        } catch (Throwable t) {
            failed("EntityViewRenderEvent.FogColors", t);
            return null;
        }
    }

    /** [luagui] EntityRenderer.orientCamera's EntityViewRenderEvent.CameraSetup: {yaw, pitch, roll} as the handlers
     *  leave them, or null when they are unchanged */
    static float[] cameraSetup(float partial, float yaw, float pitch, float roll) {
        Minecraft mc = Minecraft.getMinecraft();
        World w = mc.world;
        Entity e = mc.getRenderViewEntity();
        if (w == null || e == null) return null;
        try {
            net.minecraftforge.client.event.EntityViewRenderEvent.CameraSetup ev = new net.minecraftforge.client.event.EntityViewRenderEvent.CameraSetup(
                mc.entityRenderer, e, viewState(w, e, partial), partial, yaw, pitch, roll);
            net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(ev);
            if (ev.getYaw() == yaw && ev.getPitch() == pitch && ev.getRoll() == roll) return null;
            return new float[] {ev.getYaw(), ev.getPitch(), ev.getRoll()};
        } catch (Throwable t) {
            failed("EntityViewRenderEvent.CameraSetup", t);
            return null;
        }
    }

    /** [luagui] EntityRenderer.getFOVModifier's ForgeHooksClient.getFOVModifier: EntityViewRenderEvent.FOVModifier */
    static float fovModifier(float partial, float fov) {
        Minecraft mc = Minecraft.getMinecraft();
        World w = mc.world;
        Entity e = mc.getRenderViewEntity();
        if (w == null || e == null) return fov;
        try {
            net.minecraftforge.client.event.EntityViewRenderEvent.FOVModifier ev = new net.minecraftforge.client.event.EntityViewRenderEvent.FOVModifier(
                mc.entityRenderer, e, viewState(w, e, partial), partial, fov);
            net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(ev);
            return ev.getFOV();
        } catch (Throwable t) {
            failed("EntityViewRenderEvent.FOVModifier", t);
            return fov;
        }
    }

    /** ForgeHooksClient.getFogDensity: a handler's EXP fog density, or -1 */
    static float fogDensity(float partial) {
        Minecraft mc = Minecraft.getMinecraft();
        World w = mc.world;
        Entity e = mc.getRenderViewEntity();
        if (w == null || e == null) return -1.0F;
        try {
            return net.minecraftforge.client.ForgeHooksClient.getFogDensity(mc.entityRenderer, e, viewState(w, e, partial), partial, 0.1F);
        } catch (Throwable t) {
            failed("EntityViewRenderEvent.FogDensity", t);
            return -1.0F;
        }
    }

    /* -Dslopcraft.forge.traceBiome=true: the client player's biome in the log whenever it changes (a debugging aid) */
    private static final boolean TRACE_BIOME = Boolean.getBoolean("slopcraft.forge.traceBiome");
    private static net.minecraft.world.biome.Biome lastBiome;
    /* -Dslopcraft.forge.findBiome=<registry name>: once per world, the nearest place of that biome to the player (its
     * world's own BiomeProvider, in 32-block steps out to 8192 blocks) in the log (a debugging aid: where to test) */
    private static final String FIND_BIOME = System.getProperty("slopcraft.forge.findBiome");
    private static World findIn;

    private static void findBiome(World client, Entity e) {
        try {
            World s = slopcraft.forge.Peers.world(client.provider.getDimension(), false);
            net.minecraft.world.biome.BiomeProvider bp = (s != null ? s : client).getBiomeProvider();
            int cx = (int) e.posX, cz = (int) e.posZ;
            for (int r = 0; r <= 256; r++) {
                for (int i = -r; i <= r; i++) {
                    for (int k = 0; k < 4; k++) {
                        int dx = k == 0 ? i : k == 1 ? i : k == 2 ? -r : r, dz = k == 0 ? -r : k == 1 ? r : i;
                        if (k >= 2 && (i == -r || i == r)) continue;
                        int x = cx + dx * 32, z = cz + dz * 32;
                        net.minecraft.world.biome.Biome b = bp.getBiomes(null, x, z, 1, 1, false)[0];
                        if (b != null && FIND_BIOME.equals(String.valueOf(b.getRegistryName()))) {
                            Host.log(0, "forge: nearest " + FIND_BIOME + " at " + x + " " + z);
                            return;
                        }
                    }
                }
            }
            Host.log(0, "forge: no " + FIND_BIOME + " within 8192 blocks");
        } catch (Throwable t) {
            Host.log(1, "forge: finding biome " + FIND_BIOME + ": " + t);
        }
    }

    /* the fog a RenderFogEvent handler sets (GlStateManager.setFog*) */
    private static boolean capturing;
    private static int fogMode;
    private static float fogStart, fogEnd, fogDensity;
    private static int fogDistanceMode;
    private static int lastDistanceMode = -2;   // (the trace: logged when it changes; -1 no handler set the fog)
    private static boolean fogSet;

    /** GlStateManager.glFogi / GL11.glFogi outside a recording: during a RenderFogEvent a handler's fog mode or
     *  NV_fog_distance's mode (GL_FOG_DISTANCE_MODE_NV), which the engine sets with the rest */
    public static void fogi(int pname, int param) {
        if (!capturing) return;
        if (pname == 2917) { fogSet = true; fogMode = param; }                  // GL_FOG_MODE
        else if (pname == 34138) { fogSet = true; fogDistanceMode = param; }   // GL_FOG_DISTANCE_MODE_NV
    }

    /** GlStateManager.setFog / setFogStart / setFogEnd / setFogDensity (0 or negative: that one unchanged) */
    public static void fog(int mode, float start, float end, float density) {
        if (Draw.recording()) { Draw.fog(mode, start, end, density); return; }
        if (slopcraft.forge.GuiOps.recording()) { slopcraft.forge.GuiOps.fog(mode, start, end, density); return; }   // r4: a screen's
        if (!capturing) return;
        fogSet = true;
        if (mode != 0) fogMode = mode;
        if (start >= 0.0F) fogStart = start;
        if (end >= 0.0F) fogEnd = end;
        if (density >= 0.0F) fogDensity = density;
    }

    /** ForgeHooksClient.onFogRender after the engine set its linear fog (mode -1 sky, 0 terrain): the fog the handlers
     *  set, {GL mode or 0, start, end, density} with -1 for what they left alone, or null */
    static float[] fogRender(int mode, float far, float partial) {
        Minecraft mc = Minecraft.getMinecraft();
        World w = mc.world;
        Entity e = mc.getRenderViewEntity();
        if (w == null || e == null) return null;
        if (FIND_BIOME != null && w != findIn) { findIn = w; findBiome(w, e); }
        if (TRACE_BIOME) {
            net.minecraft.world.biome.Biome b = w.getBiome(new net.minecraft.util.math.BlockPos(e));
            if (b != lastBiome) { lastBiome = b; Host.log(0, "forge: biome at " + (int) e.posX + " " + (int) e.posZ + ": " + b.getRegistryName()); }
        }
        capturing = true;
        fogSet = false;
        fogMode = 0; fogStart = fogEnd = fogDensity = -1.0F; fogDistanceMode = 0;
        try {
            net.minecraftforge.client.ForgeHooksClient.onFogRender(mc.entityRenderer, e, viewState(w, e, partial), partial, mode, far);
        } catch (Throwable t) {
            failed("EntityViewRenderEvent.RenderFogEvent", t);
        } finally {
            capturing = false;
        }
        if (TRACE_BIOME && (fogSet ? fogDistanceMode : -1) != lastDistanceMode) {
            lastDistanceMode = fogSet ? fogDistanceMode : -1;
            Host.log(0, fogSet ? "forge: a fog handler set mode " + fogMode + ", start " + fogStart + ", end " + fogEnd + ", distance mode "
                                 + fogDistanceMode + " (the context " + (GLInfo.has("GL_NV_fog_distance") ? "has" : "has no") + " NV_fog_distance)"
                               : "forge: no fog handler sets the fog");
        }
        return fogSet ? new float[] {fogMode, fogStart, fogEnd, fogDensity, fogDistanceMode} : null;
    }
}
