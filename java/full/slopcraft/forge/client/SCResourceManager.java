/* SCResourceManager - Minecraft.getResourceManager() for a Forge mod: the engine's resource stack (the default
 * resources, the selected resource packs, every mod's assets) read through NativeBridge.assetRead, and the reload
 * listeners a mod registers, called when the engine's resources are (re)loaded - before FML's init, as vanilla's
 * FMLClientHandler.finishMinecraftLoading does it. */
package slopcraft.forge.client;

import java.io.ByteArrayInputStream;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.Collections;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

import net.minecraft.client.resources.IReloadableResourceManager;
import net.minecraft.client.resources.IResource;
import net.minecraft.client.resources.IResourceManagerReloadListener;
import net.minecraft.client.resources.IResourcePack;
import net.minecraft.client.resources.data.IMetadataSection;
import net.minecraft.util.ResourceLocation;
import slopcraft.forge.Host;
import slopcraft.forge.NativeBridge;

public final class SCResourceManager extends net.minecraft.client.resources.SimpleReloadableResourceManager {
    public static final SCResourceManager INSTANCE = new SCResourceManager();

    private final List<IResourceManagerReloadListener> listeners = new ArrayList<>();

    private SCResourceManager() { super(null); }

    /** packs a mod gave SimpleReloadableResourceManager.reloadResourcePack (and not Minecraft's defaults): read the same
     *  way, above those */
    private static final List<IResourcePack> EXTRA = new ArrayList<>();
    public static void addPack(IResourcePack pack) {
        if (pack == null) return;
        synchronized (EXTRA) { if (EXTRA.contains(pack)) return; EXTRA.add(pack); }
        net.minecraft.client.Minecraft mc = net.minecraft.client.Minecraft.getMinecraft();
        java.util.List<IResourcePack> d = mc == null ? null : mc.sc_defaultPacks();
        int n = d == null ? 0 : d.size();
        synchronized (EXTRA) { n += EXTRA.size(); }
        slopcraft.forge.Engine.packsChanged(n);
    }

    public Set<String> getResourceDomains() {
        Set<String> d = new LinkedHashSet<>();
        d.add("minecraft");
        for (slopcraft.forge.SCModContainer m : slopcraft.forge.ModLoader.containers()) d.add(m.getModId());
        for (IResourcePack p : packs()) {
            try { d.addAll(p.getResourceDomains()); } catch (Throwable t) { /* a broken pack names none */ }
        }
        return d;
    }

    /** the packs mods added to Minecraft's defaults (a snapshot: a mod may add one while the engine reads) */
    private static List<IResourcePack> packs() {
        net.minecraft.client.Minecraft mc = net.minecraft.client.Minecraft.getMinecraft();
        List<IResourcePack> l = mc == null ? null : mc.sc_defaultPacks();
        List<IResourcePack> out = new ArrayList<>();
        if (l != null) synchronized (l) { out.addAll(l); }
        synchronized (EXTRA) { for (IResourcePack p : EXTRA) if (!out.contains(p)) out.add(p); }
        return out;
    }

    /** the engine's asset lookup before a mod's own jar (mods.h g_mods_pack_read_hook): the newest pack that has it, as
     *  FallbackResourceManager asks them; ns "*" is every pack's copy of path in each of its domains, one after the
     *  other (the .lang files, which are merged) */
    static byte[] packRead(String ns, String path) {
        List<IResourcePack> packs = packs();
        if (packs.isEmpty() || ns == null || path == null) return null;
        try {
            if (ns.equals("*")) {
                java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
                for (IResourcePack p : packs)
                    for (String dom : p.getResourceDomains()) {
                        ResourceLocation loc = new ResourceLocation(dom, path);
                        if (!p.resourceExists(loc)) continue;
                        try (InputStream in = p.getInputStream(loc)) { out.write(readAll(in)); out.write('\n'); }
                    }
                return out.size() == 0 ? null : out.toByteArray();
            }
            ResourceLocation loc = new ResourceLocation(ns, path);
            for (int i = packs.size() - 1; i >= 0; i--) {
                IResourcePack p = packs.get(i);
                if (!p.resourceExists(loc)) continue;
                try (InputStream in = p.getInputStream(loc)) { return readAll(in); }
            }
        } catch (Throwable t) {
            Host.log(1, "forge: reading " + ns + ":" + path + " from a mod's resource pack: " + t);
        }
        return null;
    }

    private static byte[] readAll(InputStream in) throws IOException {
        java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
        return out.toByteArray();
    }

    public IResource getResource(ResourceLocation location) throws IOException {
        byte[] b = NativeBridge.assetRead(location.getNamespace(), location.getPath());
        if (b == null) throw new FileNotFoundException(location.toString());
        return new Resource(location, b);
    }

    public List<IResource> getAllResources(ResourceLocation location) throws IOException {
        return Collections.singletonList(getResource(location));
    }

    public void reloadResources(List<IResourcePack> packs) { reloadAll(); }

    public void registerReloadListener(IResourceManagerReloadListener l) {
        listeners.add(l);
        // SimpleReloadableResourceManager.registerReloadListener tells a listener about the resources right away
        try { l.onResourceManagerReload(this); }
        catch (Throwable t) { Host.log(1, "forge: a resource reload listener failed: " + t); }
    }

    private static boolean reloaded;

    /** the loader's own reload before init, for a game whose models were not baked here (no bake ran the listeners) */
    public static void reloadIfNeeded() { if (!reloaded) reloadAll(); }

    /** the engine's resources were (re)loaded: every listener, in registration order - after the models are baked,
     *  as vanilla's ModelManager is a listener registered before any mod's (slopcraft.forge.client.Models.bake) */
    public static void reloadAll() {
        reloaded = true;
        net.minecraft.client.resources.LanguageManager.sc_invalidate();   // a pack's languages
        for (IResourceManagerReloadListener l : new ArrayList<>(INSTANCE.listeners)) {
            try { l.onResourceManagerReload(INSTANCE); }
            catch (Throwable t) { Host.log(1, "forge: " + l.getClass().getName() + " failed to reload: " + t); Host.logThrowable(t); }
        }
    }

    private static net.minecraft.client.resources.data.MetadataSerializer serializer;

    /** Minecraft.metadataSerializer: the section types vanilla registers (Minecraft.init) */
    static synchronized net.minecraft.client.resources.data.MetadataSerializer serializer() {
        if (serializer == null) {
            net.minecraft.client.resources.data.MetadataSerializer s = new net.minecraft.client.resources.data.MetadataSerializer();
            s.registerMetadataSectionType(new net.minecraft.client.resources.data.TextureMetadataSectionSerializer(), net.minecraft.client.resources.data.TextureMetadataSection.class);
            s.registerMetadataSectionType(new net.minecraft.client.resources.data.FontMetadataSectionSerializer(), net.minecraft.client.resources.data.FontMetadataSection.class);
            s.registerMetadataSectionType(new net.minecraft.client.resources.data.AnimationMetadataSectionSerializer(), net.minecraft.client.resources.data.AnimationMetadataSection.class);
            s.registerMetadataSectionType(new net.minecraft.client.resources.data.PackMetadataSectionSerializer(), net.minecraft.client.resources.data.PackMetadataSection.class);
            s.registerMetadataSectionType(new net.minecraft.client.resources.data.LanguageMetadataSectionSerializer(), net.minecraft.client.resources.data.LanguageMetadataSection.class);
            serializer = s;
        }
        return serializer;
    }

    /** SimpleResource: the bytes, and the sections of the .mcmeta beside them (a texture's animation) */
    static final class Resource implements IResource {
        private final ResourceLocation loc;
        private final byte[] data;
        private com.google.gson.JsonObject meta;
        private boolean metaRead;
        Resource(ResourceLocation loc, byte[] data) { this.loc = loc; this.data = data; }
        public ResourceLocation getResourceLocation() { return loc; }
        public InputStream getInputStream() { return new ByteArrayInputStream(data); }
        private synchronized com.google.gson.JsonObject meta() {
            if (!metaRead) {
                metaRead = true;
                byte[] b = NativeBridge.assetRead(loc.getNamespace(), loc.getPath() + ".mcmeta");
                if (b != null) {
                    try { meta = new com.google.gson.JsonParser().parse(new String(b, java.nio.charset.StandardCharsets.UTF_8)).getAsJsonObject(); }
                    catch (Throwable t) { Host.log(1, "forge: " + loc + ".mcmeta: " + t); }
                }
            }
            return meta;
        }
        public boolean hasMetadata() { return meta() != null; }
        public <T extends IMetadataSection> T getMetadata(String section) {
            com.google.gson.JsonObject m = meta();
            return m == null ? null : serializer().parseMetadataSection(section, m);
        }
        public String getResourcePackName() { return "slopcraft"; }
        public void close() {}
    }
}
