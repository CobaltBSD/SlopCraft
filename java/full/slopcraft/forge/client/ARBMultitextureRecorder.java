/* ARBMultitextureRecorder - ARB_multitexture's calls the replay carries, as GL13Recorder carries GL 1.3's: the texture
 * unit a mod makes active and the light map coordinates it sets (OpenGlHelper.setActiveTexture and
 * setLightmapTextureCoords take ARB_multitexture's on a context without GL 1.3). Written by hand; ShimGen makes the
 * ARBMultitexture methods of the same name and signature call these (java/tools/ShimGen.java, emitRealGl). */
package slopcraft.forge.client;

public final class ARBMultitextureRecorder {
    private ARBMultitextureRecorder() {}

    public static void glActiveTextureARB(int p0) { Draw.activeTexture(p0); }
    public static void glMultiTexCoord2fARB(int p0, float p1, float p2) { Draw.multiTexCoord(p0, p1, p2); }
}
