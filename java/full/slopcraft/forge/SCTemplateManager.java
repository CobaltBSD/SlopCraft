/* SCTemplateManager - vanilla's TemplateManager, with a template's registry numbers the save's on disk and the game's
 * in memory. [r4]
 *
 * A Template holds what tile entities and entities hold - an item's enchantment ids, a mob's potion ids - as numbers.
 * Under FML those are the world's numbers everywhere, because GameData.injectSnapshot makes every registry's ids the
 * save's; here the game keeps its own ids and translates what a save holds as it is read and written (src/world.c,
 * src/mods_reg.c). So a template read - from the save's structures/ or from a jar, as a mod's structure is - comes
 * through the save's numbering into the game's (NativeBridge.regidsTemplate), and one written goes back to the save's,
 * exactly as the engine's own TemplateManager (src/gen_structures.c, src/structure_block.c) does. Everything else is
 * vanilla's bytecode: the cache, the order of the folder and the jar, the data fixer. */
package slopcraft.forge;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.Map;
import java.util.Set;

import net.minecraft.nbt.CompressedStreamTools;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.server.MinecraftServer;
import net.minecraft.util.ResourceLocation;
import net.minecraft.util.datafix.DataFixer;
import net.minecraft.world.gen.structure.template.Template;
import net.minecraft.world.gen.structure.template.TemplateManager;

public final class SCTemplateManager extends TemplateManager {
    private final String folder;
    /** the templates already in the game's numbering: read through it, or made here (getTemplate's empty one) */
    private final Set<Template> ours = Collections.newSetFromMap(new IdentityHashMap<Template, Boolean>());
    private static java.lang.reflect.Field templatesField;

    public SCTemplateManager(String baseFolder, DataFixer fixer) {
        super(baseFolder, fixer);
        this.folder = baseFolder;
    }

    @SuppressWarnings("unchecked")
    private Map<String, Template> templates() {
        try {
            if (templatesField == null) {
                for (String n : new String[] {"field_186240_a", "templates"}) {
                    try { templatesField = TemplateManager.class.getDeclaredField(n); break; }
                    catch (NoSuchFieldException ignored) { /* the other name */ }
                }
                if (templatesField != null) templatesField.setAccessible(true);
            }
            return templatesField == null ? null : (Map<String, Template>) templatesField.get(this);
        } catch (ReflectiveOperationException | RuntimeException e) {
            Host.log(1, "forge: TemplateManager.templates: " + e);
            return null;
        }
    }

    /** a template's compound through the save's numbering (to the save's when toWorld) */
    private static NBTTagCompound translate(NBTTagCompound n, boolean toWorld) {
        try {
            ByteArrayOutputStream bo = new ByteArrayOutputStream();
            CompressedStreamTools.write(n, new DataOutputStream(bo));
            byte[] r = NativeBridge.regidsTemplate(bo.toByteArray(), toWorld);
            if (r == null || r.length == 0) return n;
            return CompressedStreamTools.read(new DataInputStream(new ByteArrayInputStream(r)));
        } catch (Throwable t) {
            Host.log(1, "forge: a structure template's registry numbers: " + t);
            return n;
        }
    }

    private void adopt(Template t) {
        if (t == null || !ours.add(t)) return;
        t.read(translate(t.writeToNBT(new NBTTagCompound()), false));
    }

    @Override
    public Template getTemplate(MinecraftServer server, ResourceLocation id) {
        Template t = super.getTemplate(server, id);
        ours.add(t);            // read through get (adopted there), or a new empty one: the game's either way
        return t;
    }

    @Override
    public Template get(MinecraftServer server, ResourceLocation id) {
        Template t = super.get(server, id);
        adopt(t);
        return t;
    }

    @Override
    public boolean readTemplate(ResourceLocation id) {
        boolean r = super.readTemplate(id);
        Map<String, Template> m = templates();
        if (r && m != null) adopt(m.get(id.getPath()));
        return r;
    }

    @Override
    public boolean writeTemplate(MinecraftServer server, ResourceLocation id) {
        String path = id.getPath();
        Map<String, Template> m = templates();
        if (m == null) return super.writeTemplate(server, id);
        if (server == null || !m.containsKey(path)) return false;
        File dir = new File(folder);
        if (!dir.exists() ? !dir.mkdirs() : !dir.isDirectory()) return false;
        try (FileOutputStream out = new FileOutputStream(new File(dir, path + ".nbt"))) {
            CompressedStreamTools.writeCompressed(translate(m.get(path).writeToNBT(new NBTTagCompound()), true), out);
            return true;
        } catch (Throwable t) {
            return false;
        }
    }

    @Override
    public void remove(ResourceLocation id) {
        Map<String, Template> m = templates();
        if (m != null) ours.remove(m.get(id.getPath()));
        super.remove(id);
    }
}
