/* StubCheck - the generated stubs the 39-mod corpus (and AoA, Avaritia, IC2, UBC, TF) reaches, each called as the mod
 * that reaches it calls it, with what came back written to config/fgmisctest.txt ("stub <what> <result>"). Client
 * checks run once at client tick 100, the screens a mod opens from 300 on, five seconds each, the server's at the player's 120th tick.
 * Each is in its own try: one that throws is logged ("stub <what> FAILED ...") and the rest still run. */
package com.example.fgmisctest;

import java.util.List;

import net.minecraft.client.Minecraft;
import net.minecraft.entity.player.EntityPlayerMP;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.WorldServer;

final class StubCheck {
    private StubCheck() {}

    interface Check { Object run() throws Exception; }

    static void check(String what, Check c) {
        try {
            Object r = c.run();
            FgMiscTest.log("stub " + what + " " + r);
        } catch (Throwable t) {
            FgMiscTest.log("stub " + what + " FAILED " + t);
        }
    }

    /* ---- the client's, once a world is in */
    static void client(final Minecraft mc) {
        final BlockPos at = new BlockPos(mc.player.posX, mc.player.posY - 1, mc.player.posZ);
        check("getTickLength", () -> mc.getTickLength() >= 0.0F);
        check("isReducedDebug", mc::isReducedDebug);
        check("getGLMaximumTextureSize", () -> Minecraft.getGLMaximumTextureSize() >= 1024);
        check("getProxy", () -> mc.getProxy() == java.net.Proxy.NO_PROXY);
        check("getSessionService", () -> mc.getSessionService().getTextures(mc.getSession().getProfile(), false).size());
        check("getSkinManager", () -> mc.getSkinManager().loadSkinFromCache(mc.getSession().getProfile()).isEmpty());
        check("getSaveLoader", () -> {
            net.minecraft.world.storage.ISaveFormat f = mc.getSaveLoader();
            List<net.minecraft.world.storage.WorldSummary> l = f.getSaveList();
            net.minecraft.world.storage.WorldInfo wi = f.getWorldInfo(l.isEmpty() ? "none" : l.get(0).getFileName());
            return l.size() + " " + (wi == null ? "null" : wi.getWorldName() + "/" + wi.getTerrainType().getName() + "/" + (wi.getSeed() != 0));
        });
        check("getRenderViewEntity", () -> mc.getRenderViewEntity() == mc.player);
        check("setRenderViewEntity", () -> {
            net.minecraft.entity.Entity other = null;
            for (net.minecraft.entity.Entity e : mc.world.getLoadedEntityList()) if (e != mc.player) { other = e; break; }
            if (other == null) return "no entity";
            mc.setRenderViewEntity(other);
            boolean moved = mc.getRenderViewEntity() == other;
            mc.setRenderViewEntity(mc.player);
            return moved + " " + (mc.getRenderViewEntity() == mc.player);
        });
        check("FMLClientHandler.getClientToServerNetworkManager", () -> net.minecraftforge.fml.client.FMLClientHandler.instance().getClientToServerNetworkManager() != null);
        check("FMLClientHandler.getGuiFactoryFor", () -> net.minecraftforge.fml.client.FMLClientHandler.instance().getGuiFactoryFor(
            net.minecraftforge.fml.common.Loader.instance().getIndexedModList().get(FgMiscTest.MODID)));
        check("FMLCommonHandler.getCurrentLanguage", () -> net.minecraftforge.fml.common.FMLCommonHandler.instance().getCurrentLanguage());
        check("FMLCommonHandler.getBrandings", () -> net.minecraftforge.fml.common.FMLCommonHandler.instance().getBrandings(true));
        check("FMLCommonHandler.getSavesDirectory", () -> net.minecraftforge.fml.common.FMLCommonHandler.instance().getSavesDirectory().getName());
        check("FMLCommonHandler.callFuture", () -> {
            java.util.concurrent.FutureTask<String> t = new java.util.concurrent.FutureTask<>(() -> "ran");
            net.minecraftforge.fml.common.FMLCommonHandler.instance().callFuture(t);
            return t.get();
        });
        check("ForgeHooksClient.renderMainMenu", () -> net.minecraftforge.client.ForgeHooksClient.renderMainMenu(null, mc.fontRenderer, 320, 240, "splash"));
        check("ForgeHooksClient.onScreenshot", () -> net.minecraftforge.client.ForgeHooksClient.onScreenshot(
            new java.awt.image.BufferedImage(2, 2, 2), new java.io.File("x.png")).getScreenshotFile().getName());
        check("LanguageMap.parseLangFile", () -> net.minecraft.util.text.translation.LanguageMap.parseLangFile(
            new java.io.ByteArrayInputStream("a.b=one %d\n#c=d\ne=f\n".getBytes("UTF-8"))));
        check("World.getLightFromNeighborsFor", () -> mc.world.getLightFromNeighborsFor(net.minecraft.world.EnumSkyBlock.SKY, at.up(2)));
        check("World.getBlockLightOpacity", () -> mc.world.getBlockLightOpacity(at));
        check("World.getChunksLowestHorizon", () -> mc.world.getChunksLowestHorizon(at.getX(), at.getZ()) > 0);
        check("World.isSpawnChunk", () -> mc.world.isSpawnChunk(at.getX() >> 4, at.getZ() >> 4));
        check("Chunk.getLowestHeight", () -> mc.world.getChunk(at).getLowestHeight() > 0);
        check("WorldClient.playSound", () -> { mc.world.playSound(at, net.minecraft.init.SoundEvents.BLOCK_NOTE_HARP, net.minecraft.util.SoundCategory.BLOCKS, 1.0F, 1.0F, false); return "ok"; });
        check("WorldClient.getChunkProvider", () -> mc.world.getChunkProvider() instanceof net.minecraft.client.multiplayer.ChunkProviderClient);
        check("RenderItem.shouldRenderItemIn3D", () -> mc.getRenderItem().shouldRenderItemIn3D(new net.minecraft.item.ItemStack(net.minecraft.init.Blocks.STONE))
            + " " + mc.getRenderItem().shouldRenderItemIn3D(new net.minecraft.item.ItemStack(net.minecraft.init.Items.STICK)));
        check("EntityRenderer.shaders", () -> {
            net.minecraft.client.renderer.EntityRenderer r = mc.entityRenderer;
            r.loadShader(new net.minecraft.util.ResourceLocation("shaders/post/invert.json"));
            String a = r.isShaderActive() + " " + (r.getShaderGroup() == null ? "null" : r.getShaderGroup().getShaderGroupName());
            r.stopUseShader();
            return a + " -> " + r.isShaderActive() + " " + r.getShaderGroup();
        });
        check("BufferBuilder.vertexState", () -> {
            net.minecraft.client.renderer.BufferBuilder b = new net.minecraft.client.renderer.BufferBuilder(256);
            b.begin(7, net.minecraft.client.renderer.vertex.DefaultVertexFormats.POSITION_TEX_COLOR);
            for (int i = 0; i < 4; i++) b.pos(i, 2 * i, 3).tex(0.5, 0.25).color(255, 128, 0, 255).endVertex();
            b.putColorRGBA(b.getColorIndex(4), 1, 2, 3, 4);
            net.minecraft.client.renderer.BufferBuilder.State s = b.getVertexState();
            int[] raw = s.getRawBuffer();
            b.setVertexState(s);
            net.minecraft.client.renderer.BufferBuilder.State s2 = b.getVertexState();
            b.finishDrawing();
            return s.getVertexCount() + " " + Float.intBitsToFloat(raw[7]) + " " + Integer.toHexString(raw[3]) + " " + Integer.toHexString(raw[9])
                + " same=" + java.util.Arrays.equals(raw, s2.getRawBuffer());
        });
        check("ChatLine", () -> new net.minecraft.client.gui.ChatLine(7, new net.minecraft.util.text.TextComponentString("hi"), 3).getChatComponent().getUnformattedText());
        check("Vector3d", () -> new net.minecraft.client.renderer.Vector3d().x);
        check("DestroyBlockProgress", () -> new net.minecraft.client.renderer.DestroyBlockProgress(1, at).getPosition().equals(at));
        check("GuiUtilRenderComponents.splitText", () -> net.minecraft.client.gui.GuiUtilRenderComponents.splitText(
            new net.minecraft.util.text.TextComponentString("one two three four five six seven"), 60, mc.fontRenderer, false, false).size());
        check("Stitcher", () -> {
            net.minecraft.client.renderer.texture.Stitcher st = new net.minecraft.client.renderer.texture.Stitcher(256, 256, 0, 0);
            net.minecraft.client.renderer.texture.TextureAtlasSprite sp = new net.minecraft.client.renderer.texture.TextureAtlasSprite("fgmisc:x") {};
            sp.setIconWidth(16);
            sp.setIconHeight(16);
            st.addSprite(sp);
            st.doStitch();
            return st.getCurrentWidth() + "x" + st.getCurrentHeight() + " " + st.getStichSlots().size();
        });
        check("ResourcePackRepository.getRepositoryEntries", () -> mc.getResourcePackRepository().getRepositoryEntries().size());
        check("ParticleDigging.Factory", () -> {
            net.minecraft.client.particle.Particle p = new net.minecraft.client.particle.ParticleDigging.Factory().createParticle(0, mc.world,
                at.getX() + 0.5, at.getY() + 1.5, at.getZ() + 0.5, 0, 0.1, 0, net.minecraft.block.Block.getStateId(net.minecraft.init.Blocks.STONE.getDefaultState()));
            ((net.minecraft.client.particle.ParticleDigging) p).setBlockPos(at);
            mc.effectRenderer.addEffect(p);
            net.minecraft.client.particle.Particle r = new net.minecraft.client.particle.ParticleRedstone.Factory().createParticle(0, mc.world,
                at.getX() + 0.5, at.getY() + 1.5, at.getZ() + 0.5, 0, 0, 0);
            mc.effectRenderer.addEffect(r);
            return p.getClass().getSimpleName() + " " + r.getClass().getSimpleName();
        });
        check("ItemRenderer.equip", () -> { mc.getItemRenderer().resetEquippedProgress(net.minecraft.util.EnumHand.MAIN_HAND); mc.getItemRenderer().updateEquippedItem(); return "ok"; });
        check("WorldVertexBufferUploader", () -> {
            net.minecraft.client.renderer.BufferBuilder b = new net.minecraft.client.renderer.BufferBuilder(64);
            b.begin(7, net.minecraft.client.renderer.vertex.DefaultVertexFormats.POSITION);
            b.pos(0, 0, 0).endVertex();
            b.finishDrawing();
            new net.minecraft.client.renderer.WorldVertexBufferUploader().draw(b);
            return b.getVertexCount();
        });
        check("BossInfoClient", () -> new net.minecraft.client.gui.BossInfoClient(new net.minecraft.network.play.server.SPacketUpdateBossInfo(
            net.minecraft.network.play.server.SPacketUpdateBossInfo.Operation.ADD, new net.minecraft.world.BossInfoServer(
                new net.minecraft.util.text.TextComponentString("b"), net.minecraft.world.BossInfo.Color.RED, net.minecraft.world.BossInfo.Overlay.PROGRESS))).getPercent());
        check("GuiScreenAdvancements.setSelectedTab", () -> {
            java.util.Iterator<net.minecraft.advancements.Advancement> roots = mc.player.connection.getAdvancementManager().getAdvancementList().getRoots().iterator();
            net.minecraft.advancements.Advancement a = roots.hasNext() ? roots.next() : null;
            new net.minecraft.client.gui.advancements.GuiScreenAdvancements(mc.player.connection.getAdvancementManager()).setSelectedTab(a);
            return a == null ? "no root" : a.getId().toString();
        });
    }

    /* ---- the screens a mod makes of vanilla's classes the engine has: shown at these client ticks */
    static void screen(final Minecraft mc, int tick) {
        switch (tick) {
        case 300: check("GuiStats", () -> { mc.displayGuiScreen(new net.minecraft.client.gui.achievement.GuiStats(null, mc.player.getStatFileWriter())); return "shown"; }); break;
        case 400: check("GuiWinGame", () -> { mc.displayGuiScreen(new net.minecraft.client.gui.GuiWinGame(false, () -> FgMiscTest.log("stub GuiWinGame.onFinished ran"))); return "shown"; }); break;
        case 500: check("GuiWinGame.close", () -> { mc.displayGuiScreen(null); return "closed"; }); break;
        case 600: check("GuiModList", () -> { mc.displayGuiScreen(new net.minecraftforge.fml.client.GuiModList(null)); return "shown"; }); break;
        case 700: check("GuiDisconnected", () -> { mc.displayGuiScreen(new net.minecraft.client.gui.GuiDisconnected(null, "connect.failed",
                    new net.minecraft.util.text.TextComponentString("a mod's message"))); return "shown"; }); break;
        case 800: check("close", () -> { mc.displayGuiScreen(null); return "closed"; }); break;
        default: break;
        }
    }

    @SuppressWarnings("unchecked")
    private static java.util.Set<net.minecraft.entity.EntityTrackerEntry> entries(net.minecraft.entity.EntityTracker t) {
        return (java.util.Set<net.minecraft.entity.EntityTrackerEntry>) net.minecraftforge.fml.relauncher.ReflectionHelper.getPrivateValue(
            net.minecraft.entity.EntityTracker.class, t, "entries", "field_72793_b");
    }

    /* ---- the server's, with the player in the world */
    static void server(final EntityPlayerMP p) {
        final WorldServer w = (WorldServer) p.world;
        final BlockPos at = new BlockPos(p.posX, p.posY, p.posZ);
        check("ChunkProviderServer.getLoadedChunkCount", () -> w.getChunkProvider().getLoadedChunkCount() > 0);
        check("ChunkProviderServer.loadChunk(runnable)", () -> {
            final boolean[] ran = {false};
            net.minecraft.world.chunk.Chunk c = w.getChunkProvider().loadChunk(at.getX() >> 4, at.getZ() >> 4, () -> ran[0] = true);
            return (c != null) + " " + ran[0];
        });
        check("EntityTracker.entries", () -> {
            java.util.Set<net.minecraft.entity.EntityTrackerEntry> s = entries(w.getEntityTracker());
            int tracked = 0, visible = 0;
            for (net.minecraft.entity.EntityTrackerEntry e : s) {
                if (e.trackingPlayers.contains(p)) tracked++;
                if (e.isVisibleTo(p)) visible++;
                e.updatePlayerEntity(p);
            }
            return s.size() + " " + tracked + " " + visible;
        });
        check("EntityTracker.sendLeashedEntitiesInChunk", () -> { w.getEntityTracker().sendLeashedEntitiesInChunk(p, w.getChunk(at)); return "ok"; });
        check("PlayerChunkMapEntry.addPlayer", () -> {
            net.minecraft.server.management.PlayerChunkMap m = w.getPlayerChunkMap();
            int cx = (at.getX() >> 4) + 40, cz = at.getZ() >> 4;
            net.minecraft.server.management.PlayerChunkMapEntry e = new net.minecraft.server.management.PlayerChunkMapEntry(m, cx, cz);
            e.addPlayer(p);
            boolean has = m.getEntry(cx, cz) != null && m.getEntry(cx, cz).containsPlayer(p);
            e.removePlayer(p);
            return has + " " + (m.getEntry(cx, cz) == null);
        });
        check("MinecraftServer.getActiveAnvilConverter", () -> p.getServer().getActiveAnvilConverter().getName());
        check("MinecraftServer.getMinecraftSessionService", () -> p.getServer().getMinecraftSessionService().fillProfileProperties(p.getGameProfile(), false) == p.getGameProfile());
        check("DimensionManager.getRegisteredDimensions", () -> net.minecraftforge.common.DimensionManager.getRegisteredDimensions().size());
        check("DimensionManager.getCurrentSaveRootDirectory", () -> net.minecraftforge.common.DimensionManager.getCurrentSaveRootDirectory().getName());
        check("FMLServerHandler.getServer", () -> net.minecraftforge.fml.server.FMLServerHandler.instance().getServer());
        check("WorldInfo.setTerrainType", () -> {
            net.minecraft.world.storage.WorldInfo i = w.getWorldInfo();
            net.minecraft.world.WorldType was = i.getTerrainType();
            i.setTerrainType(net.minecraft.world.WorldType.LARGE_BIOMES);
            String r = was.getName() + " -> " + i.getTerrainType().getName();
            i.setTerrainType(was);
            return r + " -> " + i.getTerrainType().getName();
        });
        check("AnvilChunkLoader.loadChunk__Async", () -> {
            java.io.File dir = net.minecraftforge.common.DimensionManager.getCurrentSaveRootDirectory();
            net.minecraft.world.chunk.storage.AnvilChunkLoader l = new net.minecraft.world.chunk.storage.AnvilChunkLoader(dir, p.getServer().getDataFixer());
            int cx = at.getX() >> 4, cz = at.getZ() >> 4;
            boolean gen = l.isChunkGeneratedAt(cx, cz);
            Object[] d = gen ? l.loadChunk__Async(w, cx, cz) : null;
            net.minecraft.world.chunk.Chunk c = d == null ? null : (net.minecraft.world.chunk.Chunk) d[0];
            return gen + " " + (c == null ? "null" : c.x + "," + c.z + " top=" + c.getHeightValue(8, 8)
                + " block=" + c.getBlockState(8, c.getHeightValue(8, 8) - 1, 8).getBlock().getRegistryName());
        });
        check("RegionFileCache.getChunkInputStream", () -> {
            java.io.DataInputStream in = net.minecraft.world.chunk.storage.RegionFileCache.getChunkInputStream(
                net.minecraftforge.common.DimensionManager.getCurrentSaveRootDirectory(), at.getX() >> 4, at.getZ() >> 4);
            return in == null ? "null" : net.minecraft.nbt.CompressedStreamTools.read(in).getCompoundTag("Level").getInteger("xPos") == (at.getX() >> 4);
        });
        check("EntityXPOrb.onCollideWithPlayer", () -> {
            int before = p.experienceTotal;
            net.minecraft.entity.item.EntityXPOrb orb = new net.minecraft.entity.item.EntityXPOrb(w, p.posX + 3, p.posY, p.posZ, 7);
            w.spawnEntity(orb);
            orb.delayBeforeCanPickup = 0;
            p.xpCooldown = 0;
            orb.onCollideWithPlayer(p);
            return orb.getTextureByXP() + " " + (p.experienceTotal - before) + " dead=" + orb.isDead;
        });
        check("World.sendPacketToServer(server)", () -> {
            try { w.sendPacketToServer(null); return "no throw"; } catch (UnsupportedOperationException e) { return "unsupported"; }
        });
    }
}
