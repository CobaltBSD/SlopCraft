/* MainFramebuffer - Minecraft.getFramebuffer(): the framebuffer the engine draws the frame into, as a mod finds it.
 *
 * Vanilla draws the world into a framebuffer object of the window's size (framebufferMc) and blits it to the window
 * at the end of the frame; the engine draws straight into its own target - the window's framebuffer, or the terminal
 * build's framebuffer object - as render_shader.c's "minecraft:main" does. So this is vanilla's Framebuffer over that
 * target: its framebufferObject is the engine's (binding it, or unbindFramebuffer's 0, goes back to drawing the
 * frame: GLBridge.framebufferName), its size the window's, and its framebufferTexture is "*main" - a texture of the
 * frame's pixels as they are when it is bound, copied then (src/mods_draw.c, mods_texture_gl), which is what a mod
 * reads vanilla's texture for (a blur or a distortion of the scene drawn into a framebuffer of its own). Deleting it
 * deletes nothing: it is the engine's. */
package slopcraft.forge.client;

import net.minecraft.client.renderer.GlStateManager;
import net.minecraft.client.renderer.OpenGlHelper;

public final class MainFramebuffer extends net.minecraft.client.shader.Framebuffer {
    public MainFramebuffer(int width, int height) { super(width, height, true); }

    /** the window's size (Minecraft.resize's createBindFramebuffer), the engine's framebuffer object */
    @Override
    public void createBindFramebuffer(int width, int height) {
        framebufferWidth = framebufferTextureWidth = width;
        framebufferHeight = framebufferTextureHeight = height;
        if (framebufferTexture <= 0) framebufferTexture = net.minecraft.client.renderer.texture.AbstractTexture.sc_newId("*main");
        framebufferObject = OpenGlHelper.isFramebufferEnabled() ? GLBridge.engineFramebuffer() : -1;
        depthBuffer = -1;
    }

    @Override
    public void createFramebuffer(int width, int height) { createBindFramebuffer(width, height); }

    @Override
    public void deleteFramebuffer() {}

    /** vanilla's: the frame's framebuffer bound, and the viewport the window's */
    @Override
    public void bindFramebuffer(boolean viewport) {
        if (!OpenGlHelper.isFramebufferEnabled()) return;
        OpenGlHelper.glBindFramebuffer(OpenGlHelper.GL_FRAMEBUFFER, framebufferObject);
        if (viewport) GlStateManager.viewport(0, 0, framebufferWidth, framebufferHeight);
    }

    /** the window's size now, as Minecraft.resize keeps vanilla's (once a frame: Minecraft.sc_frame) */
    public void sc_follow(int width, int height) {
        if (width != framebufferWidth || height != framebufferHeight) createBindFramebuffer(width, height);
        else if (GLBridge.ready()) framebufferObject = OpenGlHelper.isFramebufferEnabled() ? GLBridge.engineFramebuffer() : -1;
    }
}
