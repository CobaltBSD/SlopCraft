/* ObjectHolders - @GameRegistry.ObjectHolder injection (Forge's ObjectHolderRegistry), written from scratch. A class
 * annotated with a mod id fills each public static final field with the registry entry "<modid>:<field name in lower
 * case>" of the registry whose type matches the field; a field annotation names the entry itself. */
package slopcraft.forge;

import java.lang.reflect.*;
import java.util.*;
import net.minecraft.util.ResourceLocation;
import net.minecraftforge.fml.common.discovery.ASMDataTable;
import net.minecraftforge.registries.*;

public final class ObjectHolders {
    private ObjectHolders() {}
    static final class Ref { final Field field; final ResourceLocation name; Ref(Field f, ResourceLocation n) { field = f; name = n; } }
    static final List<Ref> REFS = new ArrayList<>();
    static final String ANN = "net.minecraftforge.fml.common.registry.GameRegistry$ObjectHolder";

    static void find(ASMDataTable data) {
        Map<String, String> classDomains = new HashMap<>();
        Set<String> fieldLevel = new HashSet<>();
        for (ASMDataTable.ASMData d : data.getAll(ANN)) {
            String v = (String) d.getAnnotationInfo().get("value");
            if (d.getClassName().equals(d.getObjectName())) classDomains.put(d.getClassName(), v);
        }
        for (ASMDataTable.ASMData d : data.getAll(ANN)) {
            if (d.getClassName().equals(d.getObjectName())) continue;
            String v = (String) d.getAnnotationInfo().get("value");
            String domain = classDomains.get(d.getClassName());
            if (v != null && v.indexOf(':') < 0) {
                if (domain == null) { Host.log(1, "forge: @ObjectHolder(\"" + v + "\") on " + d.getClassName() + "." + d.getObjectName() + " has no domain"); continue; }
                v = domain + ":" + v;
            }
            fieldLevel.add(d.getClassName() + "." + d.getObjectName());
            addField(d.getClassName(), d.getObjectName(), new ResourceLocation(v));
        }
        for (Map.Entry<String, String> e : classDomains.entrySet()) {
            try {
                Class<?> c = Class.forName(e.getKey(), false, ModLoader.classLoader);
                for (Field f : c.getDeclaredFields()) {
                    int mod = f.getModifiers();
                    if (!Modifier.isPublic(mod) || !Modifier.isStatic(mod) || !Modifier.isFinal(mod)) continue;
                    if (fieldLevel.contains(e.getKey() + "." + f.getName())) continue;
                    if (!IForgeRegistryEntry.class.isAssignableFrom(f.getType())) continue;
                    REFS.add(new Ref(f, new ResourceLocation(e.getValue(), f.getName().toLowerCase(Locale.ROOT))));
                }
            } catch (Throwable t) {
                Host.log(1, "forge: object holder class " + e.getKey() + ": " + t);
            }
        }
    }

    private static void addField(String cls, String field, ResourceLocation name) {
        try {
            Class<?> c = Class.forName(cls, false, ModLoader.classLoader);
            REFS.add(new Ref(c.getDeclaredField(field), name));
        } catch (Throwable t) {
            Host.log(1, "forge: object holder " + cls + "." + field + ": " + t);
        }
    }

    public static void apply() {
        for (Ref r : REFS) {
            IForgeRegistry<?> reg = RegistryManager.registryFor(r.field.getType());
            if (reg == null) continue;
            Object v = reg.containsKey(r.name) ? reg.getValue(r.name) : null;
            if (v == null) continue;
            try {
                Reflect.ensureInitialized(r.field.getDeclaringClass());
                Reflect.setField(r.field, null, v);
            } catch (Throwable t) {
                Host.log(1, "forge: could not inject " + r.name + " into " + r.field + ": " + t);
            }
        }
    }
}
