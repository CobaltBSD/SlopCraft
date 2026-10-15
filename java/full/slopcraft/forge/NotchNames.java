/* NotchNames - vanilla's obfuscated ("notch") names, for the transformers that are written against them.
 *
 * Under FML the game's classes come out of the client jar under their obfuscated names, and FML's
 * DeobfuscationTransformer (sorting index 1000) renames them - classes to MCP's names, members to SRG names
 * (FMLDeobfuscatingRemapper). A coremod whose plugin sorts before it (no @SortingIndex, or one up to 1000) sees vanilla's
 * classes as the jar has them: Xaero's minimap hooks NetHandlerPlayClient "a" (Lje;)V, which is handleJoinGame. The
 * layer's classes are already under the deobfuscated names, so LaunchClassLoader gives such transformers the class
 * renamed back to notch names (toNotch), and renames what they return forward again (fromNotch) before the
 * transformers that sort after FML's - Mixin, access transformers - get it, as FML's pipeline has it.
 *
 * The names are MCP's joined.srg (the jar's slopcraft/forge/notch.srg: its CL, FD and MD lines). A member reached
 * through a subclass (the owner a call names is not the class that declares it) is found by walking the class's
 * supers, as FMLDeobfuscatingRemapper merges its super maps; a member SRG name (func_..., field_...) names one member
 * family, so the way back to notch names can also go by the name alone. */
package slopcraft.forge;

import java.io.BufferedReader;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.Collections;
import java.util.HashMap;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;

import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.commons.ClassRemapper;
import org.objectweb.asm.commons.Remapper;

public final class NotchNames {
    private NotchNames() {}

    private static volatile boolean loaded;
    private static final Map<String, String> CLASS_N2S = new HashMap<>(), CLASS_S2N = new HashMap<>();
    /* notch owner + "/" + notch name (+ " " + notch desc for a method) -> SRG name, and back by SRG owner */
    private static final Map<String, String> FIELD_N2S = new HashMap<>(), FIELD_S2N = new HashMap<>(), FIELD_S2N_NAME = new HashMap<>();
    private static final Map<String, String> METHOD_N2S = new HashMap<>(), METHOD_S2N = new HashMap<>(), METHOD_S2N_NAME = new HashMap<>();

    private static void load() {
        if (loaded) return;
        synchronized (NotchNames.class) {
            if (loaded) return;
            try (InputStream in = NotchNames.class.getClassLoader().getResourceAsStream("slopcraft/forge/notch.srg")) {
                if (in != null) {
                    BufferedReader r = new BufferedReader(new InputStreamReader(in, StandardCharsets.UTF_8));
                    for (String l; (l = r.readLine()) != null; ) {
                        String[] f = l.split(" ");
                        if (l.startsWith("CL: ") && f.length >= 3) { CLASS_N2S.put(f[1], f[2]); CLASS_S2N.put(f[2], f[1]); }
                        else if (l.startsWith("FD: ") && f.length >= 3) {
                            int a = f[1].lastIndexOf('/'), b = f[2].lastIndexOf('/');
                            if (a < 0 || b < 0) continue;
                            FIELD_N2S.put(f[1], f[2].substring(b + 1));
                            FIELD_S2N.put(f[2], f[1].substring(a + 1));
                            FIELD_S2N_NAME.put(f[2].substring(b + 1), f[1].substring(a + 1));
                        } else if (l.startsWith("MD: ") && f.length >= 5) {
                            int a = f[1].lastIndexOf('/'), b = f[3].lastIndexOf('/');
                            if (a < 0 || b < 0) continue;
                            METHOD_N2S.put(f[1] + " " + f[2], f[3].substring(b + 1));
                            METHOD_S2N.put(f[3] + " " + f[4], f[1].substring(a + 1));
                            METHOD_S2N_NAME.put(f[3].substring(b + 1) + " " + f[4], f[1].substring(a + 1));
                        }
                    }
                }
            } catch (Exception e) {
                Host.log(1, "forge: vanilla's obfuscated names could not be read: " + e);
            }
            loaded = true;
        }
    }

    /** whether there are names to map (the full shim's jar has them) */
    public static boolean available() { load(); return !CLASS_N2S.isEmpty(); }

    /** FMLDeobfTweaker's FMLDeobfuscatingRemapper.setup, as far as mods see it. The shim has Forge's own remapper class,
     *  whose tables setup fills from Forge's deobfuscation data when FML starts; nothing here runs setup, and the
     *  rest of the class stays as it is. But mods read two of the tables by reflection: CodeChicken Lib's ObfMapping
     *  builds its SRG-to-obfuscated names from rawFieldMaps and rawMethodMaps, and when they are null - which under
     *  FML means before setup - it fails to load ("ObfMapping loaded too early"), and every mod built on it after
     *  it (Avaritia: no recipes, no textures). They are filled with the same names, from joined.srg. Once, before the
     *  mods are constructed (Host.boot). */
    public static void fillRemapper() {
        try {
            Class<?> c = Class.forName("net.minecraftforge.fml.common.asm.transformers.deobf.FMLDeobfuscatingRemapper");
            Object inst = c.getField("INSTANCE").get(null);
            for (String name : new String[] { "rawFieldMaps", "rawMethodMaps" }) {
                java.lang.reflect.Field f = c.getDeclaredField(name);
                f.setAccessible(true);
                if (f.get(inst) == null) f.set(inst, name.equals("rawFieldMaps") ? rawFieldMaps() : rawMethodMaps());
            }
        } catch (ReflectiveOperationException | RuntimeException e) {
            Host.log(1, "forge: FMLDeobfuscatingRemapper's tables could not be filled: " + e);
        }
    }

    /** FMLDeobfuscatingRemapper's rawFieldMaps: obfuscated class -> "name:null" -> SRG name. joined.srg gives no field
     *  types, which FML reads from the class files; the "name:null" entry is the one FML adds for every field. */
    public static Map<String, Map<String, String>> rawFieldMaps() {
        load();
        Map<String, Map<String, String>> out = new HashMap<>();
        for (Map.Entry<String, String> e : FIELD_N2S.entrySet()) {
            int a = e.getKey().lastIndexOf('/');
            out.computeIfAbsent(e.getKey().substring(0, a), k -> new HashMap<>()).put(e.getKey().substring(a + 1) + ":null", e.getValue());
        }
        return out;
    }

    /** FMLDeobfuscatingRemapper's rawMethodMaps: obfuscated class -> name + descriptor -> SRG name */
    public static Map<String, Map<String, String>> rawMethodMaps() {
        load();
        Map<String, Map<String, String>> out = new HashMap<>();
        for (Map.Entry<String, String> e : METHOD_N2S.entrySet()) {
            String k = e.getKey();
            int sp = k.indexOf(' '), a = k.lastIndexOf('/', sp);
            out.computeIfAbsent(k.substring(0, a), x -> new HashMap<>()).put(k.substring(a + 1, sp) + k.substring(sp + 1), e.getValue());
        }
        return out;
    }

    /** a class's MCP name from its notch name, or the name itself */
    public static String deobfClass(String notch) { load(); String s = CLASS_N2S.get(notch); return s != null ? s : notch; }
    /** a class's notch name from its MCP name, or the name itself */
    public static String obfClass(String mcp) { load(); String n = CLASS_S2N.get(mcp); return n != null ? n : mcp; }
    public static boolean isObfClass(String notch) { load(); return CLASS_N2S.containsKey(notch); }
    public static Set<String> obfClasses() { load(); return Collections.unmodifiableSet(CLASS_N2S.keySet()); }

    /* ---- the supers of a notch-named class (from the deobfuscated class's bytes), for the members it inherits */
    private static final Map<String, String[]> SUPERS = new ConcurrentHashMap<>();
    private static final String[] NONE = new String[0];

    private static String[] supersOf(String notchOwner) {
        String[] s = SUPERS.get(notchOwner);
        if (s != null) return s;
        s = NONE;
        String mcp = CLASS_N2S.get(notchOwner);
        if (mcp != null) {
            ClassLoader cl = NotchNames.class.getClassLoader();
            InputStream in = cl.getResourceAsStream("sc_vanilla/" + mcp + ".class");
            if (in == null) in = cl.getResourceAsStream(mcp + ".class");
            if (in != null) {
                try (InputStream i = in) {
                    ClassReader r = new ClassReader(i);
                    String sup = r.getSuperName();
                    String[] itf = r.getInterfaces();
                    s = new String[(sup != null ? 1 : 0) + itf.length];
                    int k = 0;
                    if (sup != null) s[k++] = obfClass(sup);
                    for (String x : itf) s[k++] = obfClass(x);
                } catch (Exception e) { s = NONE; }
            }
        }
        SUPERS.put(notchOwner, s);
        return s;
    }

    /** a notch-named method's SRG name (owner and descriptor in notch names), or the name itself */
    public static String deobfMethod(String owner, String name, String desc) {
        load();
        return deobfMethod(owner, name, desc, 0);
    }
    private static String deobfMethod(String owner, String name, String desc, int depth) {
        String s = METHOD_N2S.get(owner + "/" + name + " " + desc);
        if (s != null || depth > 32) return s != null ? s : name;
        for (String sup : supersOf(owner)) {
            String r = deobfMethod(sup, name, desc, depth + 1);
            if (!r.equals(name)) return r;
        }
        return name;
    }

    /** a notch-named field's SRG name, or the name itself */
    public static String deobfField(String owner, String name) {
        load();
        return deobfField(owner, name, 0);
    }
    private static String deobfField(String owner, String name, int depth) {
        String s = FIELD_N2S.get(owner + "/" + name);
        if (s != null || depth > 32) return s != null ? s : name;
        for (String sup : supersOf(owner)) {
            String r = deobfField(sup, name, depth + 1);
            if (!r.equals(name)) return r;
        }
        return name;
    }

    /** an SRG-named method's notch name (owner and descriptor deobfuscated), or the name itself */
    public static String obfMethod(String owner, String name, String desc) {
        load();
        String n = METHOD_S2N.get(owner + "/" + name + " " + desc);
        if (n == null) n = METHOD_S2N_NAME.get(name + " " + desc);
        return n != null ? n : name;
    }

    /** an SRG-named field's notch name, or the name itself */
    public static String obfField(String owner, String name) {
        load();
        String n = FIELD_S2N.get(owner + "/" + name);
        if (n == null) n = FIELD_S2N_NAME.get(name);
        return n != null ? n : name;
    }

    /* ---- whole classes */

    private static final Remapper TO_NOTCH = new Remapper() {
        @Override public String map(String internalName) { return obfClass(internalName); }
        @Override public String mapMethodName(String owner, String name, String desc) {
            return name.startsWith("<") ? name : obfMethod(owner, name, desc);
        }
        @Override public String mapFieldName(String owner, String name, String desc) { return obfField(owner, name); }
    };

    private static final Remapper FROM_NOTCH = new Remapper() {
        @Override public String map(String internalName) { return deobfClass(internalName); }
        @Override public String mapMethodName(String owner, String name, String desc) {
            return name.startsWith("<") ? name : deobfMethod(owner, name, desc);
        }
        @Override public String mapFieldName(String owner, String name, String desc) { return deobfField(owner, name); }
    };

    private static byte[] remap(byte[] b, Remapper r) {
        ClassReader cr = new ClassReader(b);
        ClassWriter cw = new ClassWriter(0);
        cr.accept(new ClassRemapper(cw, r), 0);
        return cw.toByteArray();
    }

    /** a deobfuscated class as the client jar has it */
    public static byte[] toNotch(byte[] b) { return b == null || !available() ? b : remap(b, TO_NOTCH); }

    /** a notch-named class deobfuscated, as FML's DeobfuscationTransformer does it */
    public static byte[] fromNotch(byte[] b) { return b == null || !available() ? b : remap(b, FROM_NOTCH); }
}
