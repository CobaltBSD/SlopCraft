/* ClassScanner - reads the annotations of a class file without loading it (Forge's ASM-based ModDiscoverer, written
 * from scratch without ASM). The annotations on the class, its fields and its methods are decoded - the runtime
 * invisible ones too, as FML's ASM scan records them (JEI finds its plugins by a CLASS-retention @JEIPlugin);
 * element values become String / Integer / Long / Float / Double / Boolean / Character / String (class descriptor) /
 * EnumValue / List / Map (nested annotation). */
package slopcraft.forge;

import java.io.*;
import java.util.*;

public final class ClassScanner {
    public static final class EnumValue {
        public final String desc, value;
        EnumValue(String d, String v) { desc = d; value = v; }
        public String toString() { return value; }
    }
    public static final class Annotation {
        public final String desc;      /* "Lnet/minecraftforge/fml/common/Mod;" */
        public final Map<String, Object> values = new LinkedHashMap<>();
        Annotation(String d) { desc = d; }
        public Object get(String k) { return values.get(k); }
        public String str(String k, String def) { Object o = values.get(k); return o instanceof String ? (String) o : def; }
        public boolean bool(String k, boolean def) { Object o = values.get(k); return o instanceof Boolean ? (Boolean) o : def; }
    }
    public static final class Member {
        public final String name, desc;
        public final int access;
        public final List<Annotation> annotations = new ArrayList<>();
        Member(String n, String d, int a) { name = n; desc = d; access = a; }
    }
    public static final class Info {
        public String name, superName;      /* internal names */
        public String[] interfaces;
        public int access;
        public final List<Annotation> annotations = new ArrayList<>();
        public final List<Member> fields = new ArrayList<>(), methods = new ArrayList<>();
        public Annotation annotation(String desc) { for (Annotation a : annotations) if (a.desc.equals(desc)) return a; return null; }
        public String className() { return name.replace('/', '.'); }
    }

    private final DataInputStream in;
    private Object[] cp;
    private int[] tags;

    private ClassScanner(byte[] data) { in = new DataInputStream(new ByteArrayInputStream(data)); }

    public static Info scan(byte[] data) throws IOException { return new ClassScanner(data).read(); }

    private Info read() throws IOException {
        if (in.readInt() != 0xCAFEBABE) throw new IOException("not a class file");
        in.readUnsignedShort();
        in.readUnsignedShort();
        int n = in.readUnsignedShort();
        cp = new Object[n];
        tags = new int[n];
        for (int i = 1; i < n; i++) {
            int tag = in.readUnsignedByte();
            tags[i] = tag;
            switch (tag) {
                case 1: cp[i] = in.readUTF(); break;
                case 3: cp[i] = in.readInt(); break;
                case 4: cp[i] = in.readFloat(); break;
                case 5: cp[i] = in.readLong(); i++; break;
                case 6: cp[i] = in.readDouble(); i++; break;
                case 7: case 8: case 16: case 19: case 20: cp[i] = in.readUnsignedShort(); break;
                case 9: case 10: case 11: case 12: case 17: case 18: in.readInt(); break;
                case 15: in.readUnsignedByte(); in.readUnsignedShort(); break;
                default: throw new IOException("bad constant pool tag " + tag);
            }
        }
        Info info = new Info();
        info.access = in.readUnsignedShort();
        info.name = className(in.readUnsignedShort());
        int sup = in.readUnsignedShort();
        info.superName = sup == 0 ? null : className(sup);
        info.interfaces = new String[in.readUnsignedShort()];
        for (int i = 0; i < info.interfaces.length; i++) info.interfaces[i] = className(in.readUnsignedShort());
        for (int k = 0; k < 2; k++) {
            int count = in.readUnsignedShort();
            for (int i = 0; i < count; i++) {
                int acc = in.readUnsignedShort();
                Member m = new Member(utf(in.readUnsignedShort()), utf(in.readUnsignedShort()), acc);
                readAttributes(m.annotations);
                (k == 0 ? info.fields : info.methods).add(m);
            }
        }
        readAttributes(info.annotations);
        return info;
    }

    private String utf(int i) { return (String) cp[i]; }
    private String className(int i) { return utf((Integer) cp[i]); }

    private void readAttributes(List<Annotation> out) throws IOException {
        int n = in.readUnsignedShort();
        for (int i = 0; i < n; i++) {
            String name = utf(in.readUnsignedShort());
            int len = in.readInt();
            if (name.equals("RuntimeVisibleAnnotations") || name.equals("RuntimeInvisibleAnnotations")) {
                int count = in.readUnsignedShort();
                for (int k = 0; k < count; k++) out.add(annotation());
            } else {
                in.skipBytes(len);
            }
        }
    }

    private Annotation annotation() throws IOException {
        Annotation a = new Annotation(utf(in.readUnsignedShort()));
        int pairs = in.readUnsignedShort();
        for (int i = 0; i < pairs; i++) {
            String k = utf(in.readUnsignedShort());
            a.values.put(k, elementValue());
        }
        return a;
    }

    /* A class-valued element (@CapabilityInject(IEnergyStorage.class)): FML's ASMDataTable holds these as ASM's Type,
     * and Forge's own code casts to it (CapabilityManager.injectCapabilities). When ASM is on the class path - the
     * full shim puts it there - it is a real Type; without it, the descriptor string the loader-only shim uses. */
    private static java.lang.reflect.Method asmGetType;
    private static boolean asmLooked;

    static Object classValue(String desc) {
        if (!asmLooked) {
            asmLooked = true;
            try { asmGetType = Class.forName("org.objectweb.asm.Type").getMethod("getType", String.class); }
            catch (ReflectiveOperationException | LinkageError e) { asmGetType = null; }
        }
        if (asmGetType == null) return desc;
        try { return asmGetType.invoke(null, desc); } catch (ReflectiveOperationException e) { return desc; }
    }

    private Object elementValue() throws IOException {
        int tag = in.readUnsignedByte();
        switch (tag) {
            case 'B': return (byte) (int) (Integer) cp[in.readUnsignedShort()];
            case 'C': return (char) (int) (Integer) cp[in.readUnsignedShort()];
            case 'S': return (short) (int) (Integer) cp[in.readUnsignedShort()];
            case 'Z': return ((Integer) cp[in.readUnsignedShort()]) != 0;
            case 'I': case 'J': case 'F': case 'D': return cp[in.readUnsignedShort()];
            case 's': return utf(in.readUnsignedShort());
            case 'e': { String d = utf(in.readUnsignedShort()); return new EnumValue(d, utf(in.readUnsignedShort())); }
            case 'c': return classValue(utf(in.readUnsignedShort()));
            case '@': {
                Annotation a = annotation();
                Map<String, Object> m = new LinkedHashMap<>(a.values);
                m.put("__desc", a.desc);
                return m;
            }
            case '[': {
                int n = in.readUnsignedShort();
                List<Object> l = new ArrayList<>();
                for (int i = 0; i < n; i++) l.add(elementValue());
                return l;
            }
            default: throw new IOException("bad element value tag " + (char) tag);
        }
    }
}
